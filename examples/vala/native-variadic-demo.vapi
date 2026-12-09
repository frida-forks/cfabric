[CCode (cheader_filename = "native_variadic.h")]
namespace NativeVariadic {
    [CCode (cname = "demo_variadic_read_tail")]
    public int read_tail (va_list args);
    [CCode (cname = "demo_variadic_format_integer")]
    public int format_integer (string format, va_list args);
    [CCode (cname = "demo_variadic_call_vala")]
    public int call_vala ();
    [CCode (cname = "demo_variadic_c_packed", sentinel = "")]
    public int read_packed (int a, int b, int c, int d, int e, int f, int g, int h,
                            double p, double q, double r, double s, double t, double u, double v, double w,
                            int8 marker, uint16 count, float fraction, int first, int middle, int last, ...);
}
