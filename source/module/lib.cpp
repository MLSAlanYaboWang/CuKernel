#include "lib.hpp"
#include "types.hpp"

using cu::u8;
using cu::usize;

extern "C" {

void* memset(void* destination, int value, usize count)
{
    auto* bytes = static_cast<u8*>(destination);
    const u8 pattern = static_cast<u8>(value);
    for (usize index = 0; index < count; ++index) {
        bytes[index] = pattern;
    }
    return destination;
}

void* memcpy(void* destination, const void* source, usize count)
{
    auto* output = static_cast<u8*>(destination);
    const auto* input = static_cast<const u8*>(source);
    for (usize index = 0; index < count; ++index) {
        output[index] = input[index];
    }
    return destination;
}

void* memmove(void* destination, const void* source, usize count)
{
    auto* output = static_cast<u8*>(destination);
    const auto* input = static_cast<const u8*>(source);

    if (output < input) {
        for (usize index = 0; index < count; ++index) {
            output[index] = input[index];
        }
    } else if (output > input) {
        for (usize index = count; index != 0; --index) {
            output[index - 1] = input[index - 1];
        }
    }
    return destination;
}

int memcmp(const void* left, const void* right, usize count)
{
    const auto* a = static_cast<const u8*>(left);
    const auto* b = static_cast<const u8*>(right);
    for (usize index = 0; index < count; ++index) {
        if (a[index] != b[index]) {
            return static_cast<int>(a[index]) - static_cast<int>(b[index]);
        }
    }
    return 0;
}

usize strlen(const char* text)
{
    usize length = 0;
    while (text[length] != '\0') {
        ++length;
    }
    return length;
}

int strcmp(const char* left, const char* right)
{
    while (*left != '\0' && *left == *right) {
        ++left;
        ++right;
    }
    return static_cast<unsigned char>(*left) - static_cast<unsigned char>(*right);
}

int strncmp(const char* left, const char* right, usize count)
{
    for (usize index = 0; index < count; ++index) {
        const unsigned char a = static_cast<unsigned char>(left[index]);
        const unsigned char b = static_cast<unsigned char>(right[index]);
        if (a != b) {
            return static_cast<int>(a) - static_cast<int>(b);
        }
        if (a == 0) {
            return 0;
        }
    }
    return 0;
}

} // extern "C"
