<?php
function gcd($a, $b) {
    while ($b != 0) {
        $t = $b;
        $b = $a % $b;
        $a = $t;
    }
    return $a;
}

function main() {
    $r = gcd(48, 18);
    echo $r;
    return 0;
}
?>
