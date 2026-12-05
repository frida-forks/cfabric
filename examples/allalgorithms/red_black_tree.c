/*
 * Red-Black Tree (Self-Balancing Binary Search Tree)
 *
 * Source: https://github.com/AllAlgorithms/c
 * Upstream file: algorithms/data-structures/red_black_tree.c
 * License: MIT (see LICENSE in this directory)
 *
 * Adapted for CFabric: fixed missing `return create;` in newNode(),
 * replaced interactive scanf menu with a deterministic insert/traverse
 * workload, added tree cleanup, and <checksum> <ms> output.
 */

#include <stdio.h>
#include <stdlib.h>
#include <time.h>

typedef struct node {
    int val;
    struct node *par;
    struct node *left;
    struct node *right;
    int color;
} Node;

static double now_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec * 1000.0 + (double)ts.tv_nsec * 1e-6;
}

/* Create a new node */
static Node *newNode(int val, Node *par) {
    Node *create = (Node *)malloc(sizeof(Node));
    create->val = val;
    create->par = par;
    create->left = NULL;
    create->right = NULL;
    create->color = 1;
    return create;
}

/* Check the node after the insertion step */
static void checkNode(Node *node) {
    if (node == NULL || node->par == NULL) {
        return;
    }
    Node *child = node;
    if (node->color == 0 || node->par->color == 0) {
        return;
    }

    Node *parent = node->par;
    Node *grandParent = parent->par;

    if (grandParent == NULL) {
        parent->color = 0;
        return;
    }

    if (grandParent->right != NULL && grandParent->right->color == 1 &&
        grandParent->left != NULL && grandParent->left->color == 1) {
        grandParent->right->color = 0;
        grandParent->left->color = 0;
        grandParent->color = 1;
        return;
    } else {
        Node *greatGrandParent = grandParent->par;
        if (grandParent->right == parent) {
            if (parent->right == node) {
                grandParent->right = parent->left;
                if (parent->left != NULL) {
                    parent->left->par = grandParent;
                }
                parent->left = grandParent;
                grandParent->par = parent;

                parent->par = greatGrandParent;
                if (greatGrandParent != NULL) {
                    if (greatGrandParent->left != NULL &&
                        greatGrandParent->left == grandParent) {
                        greatGrandParent->left = parent;
                    } else {
                        greatGrandParent->right = parent;
                    }
                }

                parent->color = 0;
                grandParent->color = 1;
            } else {
                parent->left = child->right;
                if (child->right != NULL) {
                    child->right->par = parent;
                }
                child->right = parent;
                parent->par = child;

                grandParent->right = child->left;
                if (child->left != NULL) {
                    child->left->par = grandParent;
                }
                child->left = grandParent;
                grandParent->par = child;

                child->par = greatGrandParent;
                if (greatGrandParent != NULL) {
                    if (greatGrandParent->left != NULL &&
                        greatGrandParent->left == grandParent) {
                        greatGrandParent->left = child;
                    } else {
                        greatGrandParent->right = child;
                    }
                }

                child->color = 0;
                grandParent->color = 1;
            }
        } else {
            if (parent->left == node) {
                grandParent->left = parent->right;
                if (parent->right != NULL) {
                    parent->right->par = grandParent;
                }
                parent->right = grandParent;
                grandParent->par = parent;

                parent->par = greatGrandParent;
                if (greatGrandParent != NULL) {
                    if (greatGrandParent->left != NULL &&
                        greatGrandParent->left == grandParent) {
                        greatGrandParent->left = parent;
                    } else {
                        greatGrandParent->right = parent;
                    }
                }

                parent->color = 0;
                grandParent->color = 1;
            } else {
                parent->right = child->left;
                if (child->left != NULL) {
                    child->left->par = parent;
                }
                child->left = parent;
                parent->par = child;

                grandParent->left = child->right;
                if (child->right != NULL) {
                    child->right->par = grandParent;
                }
                child->right = grandParent;
                grandParent->par = child;

                child->par = greatGrandParent;
                if (greatGrandParent != NULL) {
                    if (greatGrandParent->left != NULL &&
                        greatGrandParent->left == grandParent) {
                        greatGrandParent->left = child;
                    } else {
                        greatGrandParent->right = child;
                    }
                }

                child->color = 0;
                grandParent->color = 1;
            }
        }
    }
}

/* Insert a node into the existing tree */
static void insertNode(int val, Node **root) {
    Node *buffRoot = *root;
    while (buffRoot) {
        if (buffRoot->val > val) {
            if (buffRoot->left != NULL) {
                buffRoot = buffRoot->left;
            } else {
                Node *toInsert = newNode(val, buffRoot);
                buffRoot->left = toInsert;
                buffRoot = toInsert;
                break;
            }
        } else {
            if (buffRoot->right != NULL) {
                buffRoot = buffRoot->right;
            } else {
                Node *toInsert = newNode(val, buffRoot);
                buffRoot->right = toInsert;
                buffRoot = toInsert;
                break;
            }
        }
    }

    while (buffRoot != *root) {
        checkNode(buffRoot);
        if (buffRoot->par == NULL) {
            *root = buffRoot;
            break;
        }
        buffRoot = buffRoot->par;
        if (buffRoot == *root) {
            buffRoot->color = 0;
        }
    }
}

static unsigned int inorderChecksum(Node *root, unsigned int h) {
    if (root == NULL) {
        return h;
    }
    h = inorderChecksum(root->left, h);
    h = h * 31u + (unsigned int)(root->val ^ (root->color * 17));
    h = inorderChecksum(root->right, h);
    return h;
}

static void freeTree(Node *root) {
    if (root == NULL) {
        return;
    }
    freeTree(root->left);
    freeTree(root->right);
    free(root);
}

int main(void) {
    const int count = 40000;
    double t0 = now_ms();

    Node *root = NULL;
    unsigned int rng = 0x517CC1B7u;
    for (int i = 0; i < count; i++) {
        rng = rng * 1664525u + 1013904223u;
        int v = (int)(rng >> 1);
        if (root == NULL) {
            root = newNode(v, NULL);
            root->color = 0;
        } else {
            insertNode(v, &root);
        }
    }

    unsigned int checksum = inorderChecksum(root, 0u);
    double elapsed = now_ms() - t0;

    printf("%u %.3f\n", checksum, elapsed);

    freeTree(root);
    return 0;
}
