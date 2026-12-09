[CCode (cheader_filename = "native_record_values.h", lower_case_cprefix = "native_records_")]
namespace NativeRecords {
    [CCode (cname = "NativeRecord", has_type_id = false,
            copy_function = "native_records_copy", destroy_function = "native_records_clear")]
    public struct Record {
        public int number;
        public double multiplier;
        public string label;
    }

    public static Record make (int number, double multiplier);
    public static Record transform (Record input, int increment) throws GLib.Error;
}
