[CCode (cheader_filename = "native_virtual_delegates.h")]
namespace NativeVirtual {
    [CCode (cname = "NativeSlotTransform", instance_pos = 1.5)]
    public delegate int Transform (int number, double scale);

    [CCode (cname = "NativeCallbackSource", lower_case_cprefix = "native_callback_source_",
            type_cname = "NativeCallbackSourceClass", type_id = "native_callback_source_get_type ()")]
    public class CallbackSource : GLib.Object {
        public CallbackSource ();
        [CCode (delegate_target_pos = 0.1, destroy_notify_pos = 1.5)]
        public virtual Transform? make (int offset) throws GLib.Error;
        public virtual unowned Transform? peek ();
    }

    [CCode (cname = "NativeCallbackFactory", lower_case_cprefix = "native_callback_factory_",
            type_cname = "NativeCallbackFactoryInterface", type_id = "native_callback_factory_get_type ()")]
    public interface CallbackFactory : GLib.Object {
        [NoWrapper]
        public abstract Transform? build (int offset);
        [NoWrapper]
        public abstract unowned Transform? view ();
    }

    [CCode (cname = "native_virtual_call_source")]
    public int call_source (CallbackSource source, int offset);
    [CCode (cname = "native_virtual_call_peek")]
    public int call_peek (CallbackSource source);
    [CCode (cname = "native_virtual_call_factory")]
    public int call_factory (CallbackFactory factory, int offset);
    [CCode (cname = "native_virtual_call_view")]
    public int call_view (CallbackFactory factory);
    [CCode (cname = "native_virtual_released")]
    public int released ();
}
