[CCode (cheader_filename = "native_values.h", lower_case_cprefix = "native_values_")]
namespace NativeValues {
    [SimpleType]
    [CCode (cname = "NativeVector", has_type_id = false)]
    public struct Vector {
        public double x;
        public double y;
    }

    [SimpleType]
    [CCode (cname = "NativePacked", has_type_id = false)]
    public struct Packed {
        public uint8 tag;
        public double value;
    }

    [CCode (cname = "NativeStamp", has_type_id = false)]
    public struct Stamp {
        public uint8 tag;
        public double checksum;
    }

    [SimpleType]
    [CCode (cname = "NativeBatch", has_type_id = false)]
    public struct Batch {
        public int count;
        public double single;
        public double total;
        public Stamp stamp;
    }

    public static Vector vector (double x, double y);
    public static Packed packed (uint8 tag, double value);
    public static void bump (ref Packed packed);
    public static Batch mix ([CCode (pos = 2)] Vector vector, [CCode (pos = 1)] int count, Packed packed);
    public static Vector unpack (Batch batch);
}
