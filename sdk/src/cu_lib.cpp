// Minimal freestanding helpers shared by the core and every module.
// Modules are compiled with -fno-builtin so these definitions cannot recurse
// into compiler-generated calls to themselves.

extern "C" void* memcpy(void* destination, const void* source, unsigned long size)
{
    unsigned char* out = static_cast<unsigned char*>(destination);
    const unsigned char* in = static_cast<const unsigned char*>(source);
    for (unsigned long index = 0; index < size; ++index) {
        out[index] = in[index];
    }
    return destination;
}

extern "C" void* memmove(void* destination, const void* source, unsigned long size)
{
    unsigned char* out = static_cast<unsigned char*>(destination);
    const unsigned char* in = static_cast<const unsigned char*>(source);
    if (out < in) {
        for (unsigned long index = 0; index < size; ++index) {
            out[index] = in[index];
        }
    } else if (out > in) {
        for (unsigned long index = size; index != 0; --index) {
            out[index - 1] = in[index - 1];
        }
    }
    return destination;
}

extern "C" void* memset(void* destination, int value, unsigned long size)
{
    unsigned char* out = static_cast<unsigned char*>(destination);
    for (unsigned long index = 0; index < size; ++index) {
        out[index] = static_cast<unsigned char>(value);
    }
    return destination;
}

extern "C" unsigned long strlen(const char* text)
{
    unsigned long length = 0;
    if (text == nullptr) {
        return 0;
    }
    while (text[length] != '\0') {
        ++length;
    }
    return length;
}
