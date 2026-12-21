#pragma once

// The API prelude plus cpp-httplib, for the three units that open sockets.
//
// httplib.h is another 693 KB, and with TLS on it pulls OpenSSL's headers in
// behind it, so http_client, agentcloud_auth and agentcloud_client each
// parsed well over a megabyte of vendored code before reaching a line of
// hanabi's. It's a second prelude rather than a line in api_prelude.h
// because the other six JSON units don't read it, and a prelude shouldn't
// couple a unit to a library it never opens.
//
// The TLS define has to be said here, before the header, the way each of the
// three sources says it: httplib's types change shape with it, so a
// precompiled copy built without it would be a quiet ODR violation rather
// than a slow build. The sources still state it themselves, which is an
// identical redefinition and keeps each file readable on its own.

#include "api_prelude.h"

#ifdef HANABI_ENABLE_TLS
#define CPPHTTPLIB_OPENSSL_SUPPORT
#endif
#include "../util/no_sigpipe.h"
#include <httplib.h>
