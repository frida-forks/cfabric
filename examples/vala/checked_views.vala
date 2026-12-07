int sum (int[] values)
    requires (values.length == 2)
    ensures (result >= 0)
{
    return values[0] + values[1];
}

int main () {
    int count = 3;
    int[] owner = new int[count];
    owner[1] = 19;
    owner[2] = 23;
    int total = 0;
    {
        unowned int[] view = owner[1:3];
        total = sum (view);
    }
    owner += 7;
    if (total == 42 && owner[3] == 7) return 0;
    return 1;
}
