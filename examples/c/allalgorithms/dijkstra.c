/*
 * Dijkstra's Shortest Path Algorithm
 *
 * Source: https://github.com/AllAlgorithms/c
 * Upstream file: algorithms/graphs/Dijkstra.c
 * License: MIT (see LICENSE in this directory)
 *
 * Adapted for CFabric: deterministic directed weighted graph (no scanf),
 * fixed FindSmallest(void) signature, clean memory teardown, and
 * <checksum> <ms> output.
 */

#include <stdio.h>
#include <stdlib.h>
#include <time.h>

typedef struct Node Node;

typedef struct Edge {
    Node *dest;
    int weight;
} Edge;

struct Node {
    int data;
    Edge **adj_list;
    Node *parent;
    int connected_vertices;
    int weight;
    int is_visited;
};

static Node **vertices;
static int N;

static double now_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec * 1000.0 + (double)ts.tv_nsec * 1e-6;
}

static Edge *createEdge(Node *dest, int weight) {
    Edge *new_edge = (Edge *)malloc(sizeof(Edge));
    new_edge->dest = dest;
    new_edge->weight = weight;
    return new_edge;
}

static void addEdge(Node *src, int weight, Node *dest) {
    Edge *new_edge = createEdge(dest, weight);
    src->adj_list[src->connected_vertices++] = new_edge;
}

static Node *FindSmallest(void) {
    Node *min = vertices[0];
    int i = 0;
    while (min->weight == -1 || min->is_visited == 1) {
        i++;
        if (i == N) {
            return NULL;
        }
        min = vertices[i];
    }

    for (; i < N; i++) {
        if (vertices[i]->weight > 0 && vertices[i]->is_visited == 0 &&
            min->weight > vertices[i]->weight) {
            min = vertices[i];
        }
    }

    return min;
}

static void Dijks(Node *start) {
    Edge **adj = start->adj_list;
    start->is_visited = 1;
    for (int i = 0; i < start->connected_vertices; i++) {
        if (adj[i]->dest->weight == -1 ||
            start->weight + adj[i]->weight < adj[i]->dest->weight) {
            adj[i]->dest->parent = start;
            adj[i]->dest->weight = start->weight + adj[i]->weight;
        }
    }

    Node *small = FindSmallest();
    if (small == NULL) {
        return;
    }

    Dijks(small);
}

static long long pathChecksum(Node *end) {
    if (end == NULL || end->parent == NULL) {
        return 0;
    }
    return pathChecksum(end->parent) + (long long)end->data;
}

int main(void) {
    N = 450;
    vertices = (Node **)malloc(sizeof(Node *) * (size_t)N);
    for (int i = 0; i < N; i++) {
        vertices[i] = (Node *)malloc(sizeof(Node));
        vertices[i]->data = i + 1;
        vertices[i]->adj_list = (Edge **)malloc(sizeof(Edge *) * (size_t)N);
        vertices[i]->parent = NULL;
        vertices[i]->connected_vertices = 0;
        vertices[i]->weight = -1;
        vertices[i]->is_visited = 0;
    }

    unsigned int rng = 0xDEADBEEFu;
    for (int i = 0; i < N; i++) {
        /* Guarantee connectivity via a ring + deterministic random shortcuts */
        addEdge(vertices[i], (i % 17) + 1, vertices[(i + 1) % N]);
        for (int e = 0; e < 12; e++) {
            rng = rng * 1664525u + 1013904223u;
            int dst = (int)((rng >> 16) % (unsigned int)N);
            if (dst != i) {
                rng = rng * 1664525u + 1013904223u;
                int w = (int)((rng >> 16) % 100u) + 1;
                addEdge(vertices[i], w, vertices[dst]);
            }
        }
    }

    double t0 = now_ms();
    long long checksum = 0;
    for (int src = 0; src < 16; src++) {
        for (int i = 0; i < N; i++) {
            vertices[i]->parent = NULL;
            vertices[i]->weight = -1;
            vertices[i]->is_visited = 0;
        }
        int s = (src * 29) % N;
        vertices[s]->weight = 0;
        Dijks(vertices[s]);
        for (int i = 0; i < N; i++) {
            checksum += (long long)vertices[i]->weight + pathChecksum(vertices[i]);
        }
    }
    double elapsed = now_ms() - t0;

    printf("%lld %.3f\n", checksum, elapsed);

    for (int i = 0; i < N; i++) {
        for (int j = 0; j < vertices[i]->connected_vertices; j++) {
            free(vertices[i]->adj_list[j]);
        }
        free(vertices[i]->adj_list);
        free(vertices[i]);
    }
    free(vertices);
    return 0;
}
