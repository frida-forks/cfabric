[CCode (cname = "modf", cheader_filename = "math.h")]
extern double split_fraction (double value, out double whole);

void main () {
    double whole = 0.0;
    var fraction = split_fraction (5.25, out whole);
    print ("whole=%.0f fraction=%.2f\n", whole, fraction);
}
