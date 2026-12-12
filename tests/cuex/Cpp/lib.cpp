// Small fixed-address CuEx library used by the PoEx/PoDL loader test.
// It is linked at 1 TiB + 1 MiB, outside the entry image at 1 TiB.

extern "C" int po_library_value(void)
{
    return 42;
}

extern "C" void _start(void)
{
    for (;;) {
    }
}
