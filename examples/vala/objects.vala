public struct Point {
    public int x;
    public int y;

    public Point.diagonal (int value) {
        x = value;
        y = value;
    }

    public void move_right (int distance) {
        x += distance;
    }

    public int coordinate_sum () {
        return x + y;
    }
}

public class Marker {
    private Point position;
    private int moves = 0;

    public Marker (Point start) {
        position = start;
    }

    public void move_right (int distance) {
        position.move_right (distance);
        moves++;
    }

    public int coordinate_sum () {
        return position.coordinate_sum ();
    }

    public inline int move_count () {
        return moves;
    }
}

void main () {
    var original = Point.diagonal (4);
    var copy = original;
    copy.move_right (3);

    var marker = new Marker (copy);
    var alias = marker;
    alias.move_right (2);

    print ("original=%d copy=%d marker=%d moves=%d\n",
           original.coordinate_sum (), copy.coordinate_sum (),
           marker.coordinate_sum (), marker.move_count ());
}
