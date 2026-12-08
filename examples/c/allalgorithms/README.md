# AllAlgorithms/c Examples for CFabric

Selected C algorithms adapted from **[AllAlgorithms/c](https://github.com/AllAlgorithms/c)** (MIT License — see [LICENSE](LICENSE)).

Each example preserves the upstream algorithm while replacing interactive `scanf`/`gets` I/O with a deterministic workload that prints `<checksum> <elapsed_ms>`, making it directly compatible with CFabric's differential verification and profiling tools (`tools/gap_diff.py`).

## Included Algorithms

| Example | Upstream Source | Compiler Workload |
| :--- | :--- | :--- |
| [knapsack_01.c](knapsack_01.c) | [`algorithms/dynamic-programming/0-1-knapsack.c`](https://github.com/AllAlgorithms/c/blob/master/algorithms/dynamic-programming/0-1-knapsack.c) | 2D dynamic programming, conditional `max` if-conversion |
| [lcs.c](lcs.c) | [`algorithms/dynamic-programming/lcs.c`](https://github.com/AllAlgorithms/c/blob/master/algorithms/dynamic-programming/lcs.c) | 2D DP table + recursive traceback, nested branches |
| [dijkstra.c](dijkstra.c) | [`algorithms/graphs/Dijkstra.c`](https://github.com/AllAlgorithms/c/blob/master/algorithms/graphs/Dijkstra.c) | Pointer-chasing adjacency lists, graph relaxation, recursion |
| [red_black_tree.c](red_black_tree.c) | [`algorithms/data-structures/red_black_tree.c`](https://github.com/AllAlgorithms/c/blob/master/algorithms/data-structures/red_black_tree.c) | Self-balancing BST rotations, pointer-heavy tree rebalancing |
| [lu_decomposition.c](lu_decomposition.c) | [`algorithms/lu_decomposition.c`](https://github.com/AllAlgorithms/c/blob/master/algorithms/lu_decomposition.c) | Dense `double` matrix LU factorization + triangular solves |
| [huffman_encoding.c](huffman_encoding.c) | [`algorithms/dynamic-programming/huffman_encoding.c`](https://github.com/AllAlgorithms/c/blob/master/algorithms/dynamic-programming/huffman_encoding.c) | Recursive min-heap (`minHeapify`), pointer-linked tree, bit packing and a data-dependent pointer walk when decoding |
| [bitonic_sort.c](bitonic_sort.c) | [`algorithms/sorting/bitonic_sort.c`](https://github.com/AllAlgorithms/c/blob/master/algorithms/sorting/bitonic_sort.c) | Compare-exchange network: a perfectly nested loop whose swap condition is a coin flip (branch entropy 1.0) |
| [radix_sort.c](radix_sort.c) | [`algorithms/sorting/Radix_Sort.c`](https://github.com/AllAlgorithms/c/blob/master/algorithms/sorting/Radix_Sort.c) | Per-decimal-digit counting sort: constant divisors (`/ place`, `% 10`), histogram, data-dependent scatter |
| [n_queens.c](n_queens.c) | [`algorithms/N-Queen.c`](https://github.com/AllAlgorithms/c/blob/master/algorithms/N-Queen.c) | Backtracking with three early-exit board scans per placement, recursion depth N |
| [matmul.c](matmul.c) | [`algorithms/math/matrix-multiplication/matmul.c`](https://github.com/AllAlgorithms/c/blob/master/algorithms/math/matrix-multiplication/matmul.c) | Dense `double` i-j-k product with a column-strided inner reduction; small leaf kernel that gets inlined into `main` |
| [trie.c](trie.c) | [`algorithms/data-structures/trie.c`](https://github.com/AllAlgorithms/c/blob/master/algorithms/data-structures/trie.c) | 26-way pointer arrays, iterative insert/search, recursive delete |

## Building and Verifying

Measure every example in one scan against Clang `-O3` -- wall clock with
bit-identical checksum verification, then the heat map, the CFG/loop topology
inspector and the branch-entropy inspector of each hotspot:

```bash
python3 tools/gap_diff.py --examples --reps 3 --topo --entropy
```

Or one example at a time:

```bash
python3 tools/gap_diff.py examples/c/allalgorithms/knapsack_01.c --reps 3 --topo
python3 tools/gap_diff.py examples/c/allalgorithms/lcs.c --reps 3 --topo
python3 tools/gap_diff.py examples/c/allalgorithms/dijkstra.c --reps 3 --topo
python3 tools/gap_diff.py examples/c/allalgorithms/red_black_tree.c --reps 3 --topo
python3 tools/gap_diff.py examples/c/allalgorithms/lu_decomposition.c --reps 3 --topo
```
