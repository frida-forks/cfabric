[CCode (cheader_filename = "native_virtual_arrays.h")]
namespace NativeArrays {
    [CCode (cname = "NativeArraySource", lower_case_cprefix = "native_array_source_",
            type_cname = "NativeArraySourceClass", type_id = "native_array_source_get_type ()")]
    public class Source : GLib.Object {
        public Source ();
        [CCode (array_length_pos = 0.1, array_length_type = "gsize")]
        public virtual int[] samples (int first,
            [CCode (array_length_pos = 1.5, array_length_type = "gsize")] int[] more) throws GLib.Error;
        public virtual int[,] matrix (int offset);
        [CCode (array_length = false, array_null_terminated = true)]
        public virtual unowned string[] names ();
    }

    [CCode (cname = "NativeArrayFactory", lower_case_cprefix = "native_array_factory_",
            type_cname = "NativeArrayFactoryInterface", type_id = "native_array_factory_get_type ()")]
    public interface Factory : GLib.Object {
        [NoWrapper]
        [CCode (array_length_type = "guint")]
        public abstract unowned uint8[] preview ();
        [NoWrapper]
        [CCode (array_length = false, array_null_terminated = true)]
        public abstract string[] labels ([CCode (array_length = true, array_null_terminated = true)] string[] requested);
    }

    [CCode (cname = "native_array_call_samples")]
    public int call_samples (Source source, int first, bool want_length);
    [CCode (cname = "native_array_call_matrix")]
    public int call_matrix (Source source);
    [CCode (cname = "native_array_call_factory")]
    public int call_factory (Factory factory);
    [CCode (cname = "native_array_counted_labels")]
    public string[] counted_labels (bool terminated);
}
