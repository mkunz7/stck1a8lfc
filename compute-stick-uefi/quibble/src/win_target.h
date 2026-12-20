#pragma once

#include <stdint.h>
#include <stddef.h>
#include <type_traits>
#include <efibind.h>
#include <efidef.h>
#include <efilink.h>

#if defined(__x86_64__) || defined(QUIBBLE_32_TO_64)
#define TARGET_WIN64 1
#else
#define TARGET_WIN32 1
#endif

#ifndef QUIBBLE_32_TO_64

template<typename T>
using win_ptr = T*;

using win_uintptr_t = uintptr_t;
using win_size_t    = size_t;
using WIN_LIST_ENTRY = LIST_ENTRY;

template<typename T>
inline constexpr T* win_host(T* p) { return p; }

inline uint64_t win_addr(const void* p) { return (uint64_t)(uintptr_t)p; }

template<typename T = void>
inline T* win_from_u64(uint64_t v) { return (T*)(uintptr_t)v; }

inline void* win_add_bytes(void* p, int64_t n) { return (uint8_t*)p + n; }

inline void WinInitializeListHead(WIN_LIST_ENTRY* h) { InitializeListHead(h); }
inline void WinInsertTailList(WIN_LIST_ENTRY* h, WIN_LIST_ENTRY* e) { InsertTailList(h, e); }
inline void WinInsertHeadList(WIN_LIST_ENTRY* h, WIN_LIST_ENTRY* e) { InsertHeadList(h, e); }
inline void WinRemoveEntryList(WIN_LIST_ENTRY* e) { RemoveEntryList(e); }
inline bool WinIsListEmpty(const WIN_LIST_ENTRY* h) { return IsListEmpty((LIST_ENTRY*)h); }

#define WIN_CR(Record, TYPE, Field) _CR(Record, TYPE, Field)

#else // QUIBBLE_32_TO_64: 32-bit IA32 UEFI host -> 64-bit Windows NT target

using win_uintptr_t = uint64_t;
using win_size_t    = uint64_t;

template<typename T>
struct win_ptr {
    uint64_t raw;

    constexpr win_ptr() = default;
    constexpr win_ptr(std::nullptr_t) : raw(0) {}
    constexpr win_ptr(int zero) : raw((uint64_t)(uint32_t)zero) {}

    constexpr win_ptr(T* p) requires (!std::is_void_v<T>)
        : raw((uint64_t)(uintptr_t)p) {}

    template<typename U>
    constexpr win_ptr(U* p) requires (std::is_void_v<T>)
        : raw((uint64_t)(uintptr_t)p) {}

    template<typename U>
    constexpr win_ptr(win_ptr<U> o) requires (std::is_void_v<T> && !std::is_void_v<U>)
        : raw(o.raw) {}

    template<typename U>
    explicit constexpr win_ptr(win_ptr<U> o) requires (!std::is_void_v<T>)
        : raw(o.raw) {}

    static constexpr win_ptr from_u64(uint64_t v) {
        win_ptr r{};
        r.raw = v;
        return r;
    }

    T* host() const requires (!std::is_void_v<T>) { return (T*)(uintptr_t)raw; }
    void* host() const requires (std::is_void_v<T>) { return (void*)(uintptr_t)raw; }

    auto operator->() const requires (!std::is_void_v<T>) { return (T*)(uintptr_t)raw; }
    auto& operator*() const requires (!std::is_void_v<T>) { return *(T*)(uintptr_t)raw; }

    explicit constexpr operator bool() const { return raw != 0; }
    explicit constexpr operator uint64_t() const { return raw; }

    friend constexpr bool operator==(win_ptr a, win_ptr b) { return a.raw == b.raw; }
    friend constexpr bool operator!=(win_ptr a, win_ptr b) { return a.raw != b.raw; }
    friend constexpr bool operator==(win_ptr a, std::nullptr_t) { return a.raw == 0; }
    friend constexpr bool operator!=(win_ptr a, std::nullptr_t) { return a.raw != 0; }
    friend constexpr bool operator<(win_ptr a, win_ptr b) { return a.raw < b.raw; }
    friend constexpr bool operator<=(win_ptr a, win_ptr b) { return a.raw <= b.raw; }
    friend constexpr bool operator>(win_ptr a, win_ptr b) { return a.raw > b.raw; }
    friend constexpr bool operator>=(win_ptr a, win_ptr b) { return a.raw >= b.raw; }

    friend constexpr bool operator==(win_ptr a, const T* b) requires (!std::is_void_v<T>) {
        return a.raw == (uint64_t)(uintptr_t)b;
    }
    friend constexpr bool operator!=(win_ptr a, const T* b) requires (!std::is_void_v<T>) {
        return a.raw != (uint64_t)(uintptr_t)b;
    }
};

static_assert(sizeof(win_ptr<void>) == 8);
static_assert(alignof(win_ptr<void>) == 8);
static_assert(std::is_trivially_copyable_v<win_ptr<void>>);
static_assert(std::is_standard_layout_v<win_ptr<void>>);

struct WIN_LIST_ENTRY {
    win_ptr<WIN_LIST_ENTRY> Flink;
    win_ptr<WIN_LIST_ENTRY> Blink;
};

static_assert(sizeof(WIN_LIST_ENTRY) == 16);
static_assert(alignof(WIN_LIST_ENTRY) == 8);

template<typename T>
inline T* win_host(win_ptr<T> p) { return p.host(); }

template<typename T>
inline T* win_host(T* p) { return p; }

template<typename T>
inline constexpr uint64_t win_addr(win_ptr<T> p) { return p.raw; }

inline uint64_t win_addr(const void* p) { return (uint64_t)(uintptr_t)p; }

template<typename T = void>
inline constexpr win_ptr<T> win_from_u64(uint64_t v) { return win_ptr<T>::from_u64(v); }

inline constexpr win_ptr<void> win_add_bytes(win_ptr<void> p, int64_t n) {
    return win_ptr<void>::from_u64((uint64_t)((int64_t)p.raw + n));
}

inline void WinInitializeListHead(WIN_LIST_ENTRY* h) {
    h->Flink = h;
    h->Blink = h;
}

inline bool WinIsListEmpty(const WIN_LIST_ENTRY* h) {
    return h->Flink.raw == (uint64_t)(uintptr_t)h;
}

inline void WinInsertTailList(WIN_LIST_ENTRY* head, WIN_LIST_ENTRY* entry) {
    WIN_LIST_ENTRY* blink = head->Blink.host();
    entry->Flink = head;
    entry->Blink = blink;
    blink->Flink = entry;
    head->Blink = entry;
}

inline void WinInsertHeadList(WIN_LIST_ENTRY* head, WIN_LIST_ENTRY* entry) {
    WIN_LIST_ENTRY* flink = head->Flink.host();
    entry->Flink = flink;
    entry->Blink = head;
    flink->Blink = entry;
    head->Flink = entry;
}

inline void WinRemoveEntryList(WIN_LIST_ENTRY* entry) {
    WIN_LIST_ENTRY* flink = entry->Flink.host();
    WIN_LIST_ENTRY* blink = entry->Blink.host();
    blink->Flink = flink;
    flink->Blink = blink;
}

#define WIN_CR(Record, TYPE, Field) ((TYPE*)((uint8_t*)win_host(Record) - offsetof(TYPE, Field)))

#endif
