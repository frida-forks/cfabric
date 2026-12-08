/*
 * N-Queens (backtracking)
 *
 * Source: https://github.com/AllAlgorithms/c
 * Upstream file: algorithms/N-Queen.c
 * License: MIT (see LICENSE in this directory)
 *
 * Adapted for CFabric: the upstream file is C++/Borland C (conio.h, cout,
 * getch, scanf), so this is the same algorithm in C99.  isSafe() keeps the
 * upstream board scans -- the row, the upper diagonal and the lower diagonal
 * are each walked over board[][] -- rather than the O(1) occupancy-array
 * trick, so the hot loops stay memory-bound with early exits; the board is
 * sized for N <= 12; nQueen() counts every solution instead of stopping at the
 * first.  Prints <checksum> <ms>.
 */

#include <stdio.h>
#include <time.h>

#define MAX_N 12
#define MIN_N 6

static double now_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec * 1000.0 + (double)ts.tv_nsec * 1e-6;
}

static long long solution_count;
static long long first_board_hash;

static int isSafe(int board[][MAX_N], int row, int col, int n) {
    for (int i = 0; i < col; i++) {
        if (board[row][i] == 1) {
            return 0;
        }
    }
    for (int i = row, j = col; i >= 0 && j >= 0; i--, j--) {
        if (board[i][j] == 1) {
            return 0;
        }
    }
    for (int i = row, j = col; i < n && j >= 0; i++, j--) {
        if (board[i][j] == 1) {
            return 0;
        }
    }
    return 1;
}

static void nQueen(int board[][MAX_N], int col, int n) {
    if (col >= n) {
        if (solution_count == 0) {
            /* hash the first solution so the board contents are checked too */
            for (int i = 0; i < n; i++)
                for (int j = 0; j < n; j++)
                    first_board_hash = first_board_hash * 31LL + board[i][j];
        }
        solution_count++;
        return;
    }
    for (int i = 0; i < n; i++) {
        if (isSafe(board, i, col, n)) {
            board[i][col] = 1;
            nQueen(board, col + 1, n);
            board[i][col] = 0;
        }
    }
}

int main(void) {
    static int board[MAX_N][MAX_N];
    for (int i = 0; i < MAX_N; i++)
        for (int j = 0; j < MAX_N; j++)
            board[i][j] = 0;

    double t0 = now_ms();
    long long checksum = 0;
    for (int n = MIN_N; n <= MAX_N; n++) {
        solution_count = 0;
        first_board_hash = 0;
        nQueen(board, 0, n);
        checksum += solution_count * n + first_board_hash;
    }
    double elapsed = now_ms() - t0;

    printf("%lld %.3f\n", checksum, elapsed);
    return 0;
}
