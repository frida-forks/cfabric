[CCode (cheader_filename = "native_variadic.h")]
namespace NativeVariadic {
    [CCode (cname = "demo_variadic_read_tail")]
    public int read_tail (va_list args);
    [CCode (cname = "demo_variadic_format_integer")]
    public int format_integer (string format, va_list args);
    [CCode (cname = "demo_variadic_call_vala")]
    public int call_vala ();
}
