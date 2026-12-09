int main () {
    var counter = new ForeignBorrow.ChildCounter (2);
    if (!typeof (ForeignBorrow.ChildCounter).is_a (typeof (ForeignBorrow.ParentCounter)))
        return 1;
    unowned ForeignBorrow.Transform? transform = counter.view ();
    if (transform == null || transform (20, 2.0) != 42) return 2;
    print ("borrowed delegate library: 42\n");
    return 0;
}
