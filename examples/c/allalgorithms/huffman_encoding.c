/*
 * Huffman Coding (greedy min-heap tree construction + bitwise encode/decode)
 *
 * Source: https://github.com/AllAlgorithms/c
 * Upstream file: algorithms/dynamic-programming/huffman_encoding.c
 * License: MIT (see LICENSE in this directory)
 *
 * Adapted for CFabric: the 6-symbol driver becomes a deterministic 256 KB text
 * over 'a'..'z' plus space, counted once per round with the letters rotated so
 * every round builds a different tree.  The min-heap (minHeapify, extractMin,
 * insertMinHeap, buildMinHeap, buildHuffmanTree) is unchanged; printCodes()
 * keeps the upstream recursion but folds each leaf's bit path into a lookup
 * table instead of printing, so the text is then encoded bit-by-bit and decoded
 * again by walking the tree one pointer at a time.  Prints <checksum> <ms>.
 */

#include <stdio.h>
#include <stdlib.h>
#include <time.h>

#define MAX_TREE_HT 100
#define NSYM 27
#define TEXT_BYTES (1 << 18)
#define ROUNDS 6

struct MinHeapNode {
    char data;
    unsigned freq;
    struct MinHeapNode *left, *right;
};

struct MinHeap {
    unsigned size;
    unsigned capacity;
    struct MinHeapNode **array;
};

static double now_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec * 1000.0 + (double)ts.tv_nsec * 1e-6;
}

static struct MinHeapNode *newNode(char data, unsigned freq) {
    struct MinHeapNode *temp = (struct MinHeapNode *)malloc(sizeof(struct MinHeapNode));
    temp->left = temp->right = NULL;
    temp->data = data;
    temp->freq = freq;
    return temp;
}

static struct MinHeap *createMinHeap(unsigned capacity) {
    struct MinHeap *minHeap = (struct MinHeap *)malloc(sizeof(struct MinHeap));
    minHeap->size = 0;
    minHeap->capacity = capacity;
    minHeap->array = (struct MinHeapNode **)malloc(minHeap->capacity * sizeof(struct MinHeapNode *));
    return minHeap;
}

static void swapMinHeapNode(struct MinHeapNode **a, struct MinHeapNode **b) {
    struct MinHeapNode *t = *a;
    *a = *b;
    *b = t;
}

/* The standard minHeapify function (recursive, as upstream). */
static void minHeapify(struct MinHeap *minHeap, int idx) {
    int smallest = idx;
    int left = 2 * idx + 1;
    int right = 2 * idx + 2;

    if (left < (int)minHeap->size && minHeap->array[left]->freq < minHeap->array[smallest]->freq)
        smallest = left;

    if (right < (int)minHeap->size && minHeap->array[right]->freq < minHeap->array[smallest]->freq)
        smallest = right;

    if (smallest != idx) {
        swapMinHeapNode(&minHeap->array[smallest], &minHeap->array[idx]);
        minHeapify(minHeap, smallest);
    }
}

static int isSizeOne(struct MinHeap *minHeap) {
    return (minHeap->size == 1);
}

static struct MinHeapNode *extractMin(struct MinHeap *minHeap) {
    struct MinHeapNode *temp = minHeap->array[0];
    minHeap->array[0] = minHeap->array[minHeap->size - 1];
    --minHeap->size;
    minHeapify(minHeap, 0);
    return temp;
}

static void insertMinHeap(struct MinHeap *minHeap, struct MinHeapNode *minHeapNode) {
    ++minHeap->size;
    int i = minHeap->size - 1;

    while (i && minHeapNode->freq < minHeap->array[(i - 1) / 2]->freq) {
        minHeap->array[i] = minHeap->array[(i - 1) / 2];
        i = (i - 1) / 2;
    }

    minHeap->array[i] = minHeapNode;
}

static void buildMinHeap(struct MinHeap *minHeap) {
    int n = minHeap->size - 1;
    for (int i = (n - 1) / 2; i >= 0; --i)
        minHeapify(minHeap, i);
}

static int isLeaf(struct MinHeapNode *root) {
    return !(root->left) && !(root->right);
}

static struct MinHeap *createAndBuildMinHeap(char data[], int freq[], int size) {
    struct MinHeap *minHeap = createMinHeap(size);

    for (int i = 0; i < size; ++i)
        minHeap->array[i] = newNode(data[i], (unsigned)freq[i]);

    minHeap->size = (unsigned)size;
    buildMinHeap(minHeap);

    return minHeap;
}

/* The main function that builds the Huffman tree. */
static struct MinHeapNode *buildHuffmanTree(char data[], int freq[], int size) {
    struct MinHeapNode *left, *right, *top;

    struct MinHeap *minHeap = createAndBuildMinHeap(data, freq, size);

    while (!isSizeOne(minHeap)) {
        left = extractMin(minHeap);
        right = extractMin(minHeap);

        /* '$' is a special value for internal nodes, not used as a symbol. */
        top = newNode('$', left->freq + right->freq);

        top->left = left;
        top->right = right;

        insertMinHeap(minHeap, top);
    }

    return extractMin(minHeap);
}

/* Upstream printCodes(): the same recursion, arr[] carrying the bit path.  At a
 * leaf the path is folded into code_bits[]/code_len[] for the encoder. */
static unsigned long long code_bits[NSYM];
static int code_len[NSYM];
static int freq[NSYM];
static unsigned char sym_index[256];

static void collectCodes(struct MinHeapNode *root, int arr[], int top) {
    if (root->left) {
        arr[top] = 0;
        collectCodes(root->left, arr, top + 1);
    }
    if (root->right) {
        arr[top] = 1;
        collectCodes(root->right, arr, top + 1);
    }
    if (isLeaf(root)) {
        int s = sym_index[(unsigned char)root->data];
        unsigned long long bits = 0;
        for (int i = 0; i < top; i++)
            bits = (bits << 1) | (unsigned long long)arr[i];
        code_bits[s] = bits;
        code_len[s] = top;
    }
}

static void freeTree(struct MinHeapNode *n) {
    if (!n) return;
    freeTree(n->left);
    freeTree(n->right);
    free(n);
}

static struct MinHeapNode *HuffmanCodes(char data[], int freq[], int size) {
    struct MinHeapNode *root = buildHuffmanTree(data, freq, size);
    int arr[MAX_TREE_HT], top = 0;
    collectCodes(root, arr, top);
    return root;
}

/* One round's workload: encode the text bit-by-bit through the code table,
 * then decode the packed stream by walking the tree one pointer at a time. */
static long long encode_decode(struct MinHeapNode *root, const unsigned char *text, int n, int round,
                               unsigned char *packed) {
    long long bits_total = 0;
    for (int s = 0; s < NSYM; s++)
        bits_total += (long long)freq[s] * code_len[s];

    long long nbytes = (bits_total + 7) >> 3;
    for (long long i = 0; i < nbytes; i++)
        packed[i] = 0;

    long long cur_bit = 0;
    for (int i = 0; i < n; i++) {
        int s = sym_index[text[i]];
        if (s > 0)
            s = 1 + (s - 1 + round) % 26;
        int len = code_len[s];
        unsigned long long bits = code_bits[s];
        for (int b = 0; b < len; b++) {
            unsigned long long bit = (bits >> (len - 1 - b)) & 1ULL;
            packed[cur_bit >> 3] |= (unsigned char)(bit << (7 - (cur_bit & 7)));
            cur_bit++;
        }
    }

    struct MinHeapNode *node = root;
    long long decoded = 0;
    for (long long b = 0; b < bits_total; b++) {
        int bit = (packed[b >> 3] >> (7 - (b & 7))) & 1;
        node = bit ? node->right : node->left;
        if (isLeaf(node)) {
            decoded++;
            node = root;
        }
    }

    return decoded + bits_total + packed[0] + packed[nbytes - 1];
}

int main(void) {
    static unsigned char text[TEXT_BYTES];
    /* A symbol's code is at most NSYM-1 bits long, so 4 bytes per symbol can
     * never overflow; only the bytes the encoder actually reaches are used. */
    static unsigned char packed[TEXT_BYTES * 4];
    char data[NSYM];

    for (int i = 0; i < NSYM; i++) {
        data[i] = (char)(i == 0 ? ' ' : 'a' + i - 1);
        sym_index[(unsigned char)data[i]] = (unsigned char)i;
    }

    unsigned int rng = 0xC0FFEEu;
    for (int i = 0; i < TEXT_BYTES; i++) {
        rng = rng * 1664525u + 1013904223u;
        unsigned r = (rng >> 13) & 1023u;
        if (r < 300u) {
            text[i] = ' ';                         /* ~29% spaces */
        } else {
            r -= 300u;
            text[i] = (unsigned char)('a' + (int)((r * r) % 26u));  /* skewed letters */
        }
    }

    double t0 = now_ms();
    long long checksum = 0;
    for (int round = 0; round < ROUNDS; round++) {
        for (int i = 0; i < NSYM; i++)
            freq[i] = 0;
        for (int i = 0; i < TEXT_BYTES; i++) {
            int s = sym_index[text[i]];
            if (s > 0)
                s = 1 + (s - 1 + round) % 26;      /* rotate the letters per round */
            freq[s]++;
        }

        struct MinHeapNode *root = HuffmanCodes(data, freq, NSYM);
        checksum += encode_decode(root, text, TEXT_BYTES, round, packed) + root->freq;
        freeTree(root);
    }
    double elapsed = now_ms() - t0;

    printf("%lld %.3f\n", checksum, elapsed);
    return 0;
}
