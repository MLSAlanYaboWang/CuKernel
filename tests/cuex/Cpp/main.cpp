// CuExTest/Cpp/main.cpp
//
// Minimal freestanding C++ example for CuLinker.  It exercises .text,
// .rodata, .data, .bss, C++ name mangling, and an absolute function pointer
// relocation (R_X86_64_64).
//
// Build and link from the repository root:
//
//   F:\LLVM\bin\clang++.exe --target=x86_64-unknown-none-elf ^
//     -std=c++20 -ffreestanding -fno-exceptions -fno-rtti -fno-pic ^
//     -fno-pie -fno-stack-protector -fno-builtin -mcmodel=large ^
//     -mgeneral-regs-only -mno-mmx -mno-sse -mno-sse2 -mno-avx ^
//     -mno-avx2 -mno-80387 -O2 ^
//     -c CuExTest\Cpp\main.cpp -o CuExTest\Cpp\main.o
//
//   DevTools\CuLinker\CuLinker.cmd CuExTest\Cpp\main.o ^
//     -o CuExTest\Cpp\main.cuex --entry _start --image-base 0x10000000000
//
// _start calls main, writes kMessage through the kernel's int 0x80 write
// syscall, and then exits through int 0x80. CuKernel's user loader maps the
// segments at 1 TiB and the stack at 2 TiB.
//
// Alternatively, run build.cmd in this directory; it invokes clang++ and
// CuLinker and writes build\main.cuex plus the unfolded build\tree.

namespace cuex_test {

using Checksum = unsigned long (*)(const char*, unsigned long);

unsigned long checksum(const char*, unsigned long);

const char kMessage[] __attribute__((used)) =
    "hello from a CuEx C++ program\n";

volatile unsigned long g_result;
char g_copy[64];
unsigned long g_length;
Checksum g_checksum = checksum;

unsigned long string_length(const char* text)
{
    unsigned long length = 0;
    while (text[length] != '\0') {
        ++length;
    }
    return length;
}

void copy_bytes(char* destination, const char* source, unsigned long count)
{
    volatile char* out = destination;
    for (unsigned long index = 0; index < count; ++index) {
        out[index] = source[index];
    }
}

unsigned long checksum(const char* text, unsigned long length)
{
    unsigned long value = 0;
    for (unsigned long index = 0; index < length; ++index) {
        value = value * 131u + static_cast<unsigned char>(text[index]);
    }
    return value;
}

unsigned long run()
{
    g_length = string_length(kMessage);
    copy_bytes(g_copy, kMessage, g_length);
    g_result = g_checksum(g_copy, g_length);
    return g_result;
}

} // namespace cuex_test

static long syscall3(long number, long a, long b, long c)
{
    long result;
    asm volatile("int $0x80"
                 : "=a"(result)
                 : "a"(number), "D"(a), "S"(b), "d"(c)
                 : "memory", "cc");
    return result;
}

extern "C" int main()
{
    return static_cast<int>(cuex_test::run() & 0x7F);
}

extern "C" void _start()
{
    const unsigned long length = cuex_test::string_length(cuex_test::kMessage);
    (void)syscall3(1, reinterpret_cast<long>(cuex_test::kMessage),
                   static_cast<long>(length), 0);
    const long code = main();
    (void)syscall3(0, code, 0, 0);
    for (;;) {
        asm volatile("pause");
    }
}
