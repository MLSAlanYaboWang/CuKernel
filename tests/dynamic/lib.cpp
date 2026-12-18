// Dynamic CuDL fixture.  CuLinker emits this as a position-independent CuDL
// with an exported function and no imports.

extern "C" int lib_value(void)
{
    return 42;
}

extern "C" int lib_add(int left, int right)
{
    return left + right;
}
