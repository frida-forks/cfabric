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

## Building and Verifying

Compare any example against Clang `-O3` with bit-identical checksum verification and topology inspection:

```bash
python3 tools/gap_diff.py examples/allalgorithms/knapsack_01.c --reps 3 --topo
python3 tools/gap_diff.py examples/allalgorithms/lcs.c --reps 3 --topo
python3 tools/gap_diff.py examples/allalgorithms/dijkstra.c --reps 3 --topo
python3 tools/gap_diff.py examples/allalgorithms/red_black_tree.c --reps 3 --topo
python3 tools/gap_diff.py examples/allalgorithms/lu_decomposition.c --reps 3 --topo
```
