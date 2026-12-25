#pragma once

// A few elements on the stack, more on the heap when a caller really has
// more. The frame builds plenty of lists whose ordinary size is known and
// small -- the runs in "3 messages", a row's section labels -- and a
// std::vector charged it a growing series of allocations for each one,
// every frame. This keeps the ordinary case in place and falls back to a
// vector rather than ever capping what a caller can hold.

#include <array>
#include <cstddef>
#include <initializer_list>
#include <span>
#include <utility>
#include <vector>

namespace hanabi {

template <typename T, std::size_t N>
class SmallVector {
  public:
    SmallVector() = default;
    SmallVector(std::initializer_list<T> values) {
        for (const T& v : values) push_back(v);
    }
    SmallVector& operator=(std::initializer_list<T> values) {
        clear();
        for (const T& v : values) push_back(v);
        return *this;
    }

    void push_back(T value) {
        if (!spill_.empty() || size_ == N) {
            if (spill_.empty()) {
                spill_.reserve(N + 1);
                for (std::size_t i = 0; i < size_; ++i)
                    spill_.push_back(std::move(inline_[i]));
            }
            spill_.push_back(std::move(value));
            return;
        }
        inline_[size_++] = std::move(value);
    }
    template <typename... Args>
    T& emplace_back(Args&&... args) {
        push_back(T{std::forward<Args>(args)...});
        return back();
    }
    void clear() {
        spill_.clear();
        size_ = 0;
    }
    [[nodiscard]] std::size_t size() const {
        return spill_.empty() ? size_ : spill_.size();
    }
    [[nodiscard]] bool empty() const { return size() == 0; }
    T& operator[](std::size_t i) { return data()[i]; }
    const T& operator[](std::size_t i) const { return data()[i]; }
    T& front() { return data()[0]; }
    const T& front() const { return data()[0]; }
    T& back() { return data()[size() - 1]; }
    const T& back() const { return data()[size() - 1]; }
    [[nodiscard]] operator std::span<T>() { return {data(), size()}; }
    [[nodiscard]] operator std::span<const T>() const {
        return {data(), size()};
    }
    T* begin() { return data(); }
    T* end() { return data() + size(); }
    const T* begin() const { return data(); }
    const T* end() const { return data() + size(); }

    template <typename Other>
    [[nodiscard]] bool operator==(const Other& other) const {
        if (size() != other.size()) return false;
        for (std::size_t i = 0; i < size(); ++i)
            if (!((*this)[i] == other[i])) return false;
        return true;
    }

  private:
    T* data() { return spill_.empty() ? inline_.data() : spill_.data(); }
    const T* data() const {
        return spill_.empty() ? inline_.data() : spill_.data();
    }
    std::array<T, N> inline_{};
    std::vector<T> spill_;
    std::size_t size_ = 0;
};

}  // namespace hanabi
