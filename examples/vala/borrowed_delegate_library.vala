namespace ForeignBorrow {
    [CCode (instance_pos = 1.5)]
    public delegate int Transform (int number, double scale);

    public class ChildCounter : ParentCounter {
        public ChildCounter (int offset) {
            base (offset);
        }
    }

    public class ParentCounter : GLib.Object {
        private Transform? stored;

        public ParentCounter (int offset) {
            stored = (number, scale) => (int) (number * scale) + offset;
        }

        public unowned Transform? view () {
            return stored;
        }
    }
}
