// The cryptographic primitives Python's standard library does not carry.
//
// The bridge sends one JSON request per line over a private pipe and reads
// one JSON answer back. Keeping this helper to X25519, P-256 and AES-GCM
// means `make muse` needs no downloaded package: macOS already ships
// CryptoKit, and the protocol logic stays readable in Python where its
// tests can reach it. Keys travel only over the pipe, never in arguments,
// files or logs.

import CryptoKit
import Foundation

func bytes(_ value: Any?) -> Data? {
    guard let text = value as? String else { return nil }
    return Data(base64Encoded: text)
}

func answer(_ value: [String: Any]) {
    guard let data = try? JSONSerialization.data(withJSONObject: value) else { return }
    FileHandle.standardOutput.write(data + Data([10]))
}

func fail() { answer(["ok": false]) }

while let line = readLine() {
    guard let raw = line.data(using: .utf8),
          let request = (try? JSONSerialization.jsonObject(with: raw)) as? [String: Any],
          let operation = request["op"] as? String else {
        fail()
        continue
    }
    do {
        switch operation {
        case "x25519_keypair":
            let key: Curve25519.KeyAgreement.PrivateKey
            if let seed = bytes(request["private"]) {
                key = try Curve25519.KeyAgreement.PrivateKey(rawRepresentation: seed)
            } else {
                key = Curve25519.KeyAgreement.PrivateKey()
            }
            answer(["ok": true,
                    "private": key.rawRepresentation.base64EncodedString(),
                    "public": key.publicKey.rawRepresentation.base64EncodedString()])
        case "x25519_dh":
            guard let seed = bytes(request["private"]), let peer = bytes(request["public"]) else { fail(); continue }
            let key = try Curve25519.KeyAgreement.PrivateKey(rawRepresentation: seed)
            let publicKey = try Curve25519.KeyAgreement.PublicKey(rawRepresentation: peer)
            let shared = try key.sharedSecretFromKeyAgreement(with: publicKey)
            // CryptoKit hands back a secret, not bytes, and the Noise
            // handshake needs the raw shared value for its own key schedule.
            let data = shared.withUnsafeBytes { Data($0) }
            guard data.count == 32, data.contains(where: { $0 != 0 }) else { fail(); continue }
            answer(["ok": true, "shared": data.base64EncodedString()])
        case "p256_keypair":
            let key: P256.KeyAgreement.PrivateKey
            if let seed = bytes(request["private"]) {
                key = try P256.KeyAgreement.PrivateKey(rawRepresentation: seed)
            } else {
                key = P256.KeyAgreement.PrivateKey()
            }
            answer(["ok": true,
                    "private": key.rawRepresentation.base64EncodedString(),
                    "public": key.publicKey.x963Representation.base64EncodedString()])
        case "p256_dh":
            guard let seed = bytes(request["private"]), let peer = bytes(request["public"]) else { fail(); continue }
            let key = try P256.KeyAgreement.PrivateKey(rawRepresentation: seed)
            let publicKey = try P256.KeyAgreement.PublicKey(x963Representation: peer)
            let shared = try key.sharedSecretFromKeyAgreement(with: publicKey)
            let data = shared.withUnsafeBytes { Data($0) }
            guard data.count == 32 else { fail(); continue }
            answer(["ok": true, "shared": data.base64EncodedString()])
        case "aes_encrypt":
            guard let key = bytes(request["key"]), let nonce = bytes(request["nonce"]),
                  let data = bytes(request["data"]) else { fail(); continue }
            let sealed = try AES.GCM.seal(
                data, using: SymmetricKey(data: key),
                nonce: AES.GCM.Nonce(data: nonce),
                authenticating: bytes(request["aad"]) ?? Data())
            answer(["ok": true,
                    "data": (sealed.ciphertext + sealed.tag).base64EncodedString()])
        case "aes_decrypt":
            guard let key = bytes(request["key"]), let nonce = bytes(request["nonce"]),
                  let data = bytes(request["data"]), data.count >= 16 else { fail(); continue }
            let box = try AES.GCM.SealedBox(
                nonce: AES.GCM.Nonce(data: nonce),
                ciphertext: data.prefix(data.count - 16), tag: data.suffix(16))
            let opened = try AES.GCM.open(
                box, using: SymmetricKey(data: key),
                authenticating: bytes(request["aad"]) ?? Data())
            answer(["ok": true, "data": opened.base64EncodedString()])
        default:
            fail()
        }
    } catch {
        fail()
    }
}
