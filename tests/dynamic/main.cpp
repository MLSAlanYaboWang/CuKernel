// Dynamic CuEx fixture.  It imports lib_value/lib_add from libtest.cudl and
// prints its argc/argv so the loader's argument stack can be checked.

extern "C" int lib_value(void);
extern "C" int lib_add(int left, int right);

static long syscall3(long number, long first, long second, long third)
{
    long result;
    asm volatile("int $0x80"
                 : "=a"(result)
                 : "a"(number), "D"(first), "S"(second), "d"(third)
                 : "memory", "cc");
    return result;
}

static unsigned long text_length(const char* text)
{
    unsigned long length = 0;
    while (text[length] != '\0') {
        ++length;
    }
    return length;
}

static void print(const char* text)
{
    (void)syscall3(1, reinterpret_cast<long>(text),
                   static_cast<long>(text_length(text)), 0);
}

static void print_number(unsigned long value)
{
    char buffer[24];
    unsigned long position = sizeof(buffer);
    buffer[--position] = '\0';
    do {
        buffer[--position] = static_cast<char>('0' + value % 10);
        value /= 10;
    } while (value != 0);
    print(&buffer[position]);
}

extern "C" int main(long argc, char** argv)
{
    print("dynamic: argc=");
    print_number(static_cast<unsigned long>(argc));
    for (long index = 0; index < argc; ++index) {
        print(" argv[");
        print_number(static_cast<unsigned long>(index));
        print("]=");
        print(argv[index]);
    }
    print("\n");

    const int value = lib_value() + lib_add(2, 3);
    print("dynamic: lib value=");
    print_number(static_cast<unsigned long>(value));
    print("\n");
    return value;
}

extern "C" __attribute__((naked, noreturn)) void _start()
{
#if defined(__x86_64__)
    // The initial stack is argc, argv[], NULL, NULL followed by the strings.
    asm volatile(
        "mov (%%rsp), %%rdi\n\t"
        "lea 8(%%rsp), %%rsi\n\t"
        "and $-16, %%rsp\n\t"
        "call main\n\t"
        "mov %%eax, %%edi\n\t"
        "xor %%eax, %%eax\n\t"
        "int $0x80\n\t"
        "1: pause\n\t"
        "jmp 1b\n\t"
        :
        :
        : "memory");
#endif
}
