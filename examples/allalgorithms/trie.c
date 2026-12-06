/*
 * Trie (insert, search, recursive delete)
 *
 * Source: https://github.com/AllAlgorithms/c
 * Upstream file: algorithms/data-structures/trie.c
 * License: MIT (see LICENSE in this directory)
 *
 * Adapted for CFabric: the printf-driven demo becomes a deterministic workload.
 * getNewTrieNode(), insert(), search(), haveChildren() and the recursive
 * deletion() are unchanged.  Each round builds 12,000 lowercase keys of length
 * 5..11 from an LCG, inserts them all, searches every key plus 4,000 absent
 * ones, deletes the even keys through deletion(), searches everything again
 * and then deletes the rest so the trie is fully released before the next
 * round.  Prints <checksum> <ms>.
 */

#include <stdio.h>
#include <stdlib.h>
#include <time.h>

#define CHAR_SIZE 26
#define NKEYS 12000
#define NABSENT 4000
#define MAX_LEN 12
#define ROUNDS 3

// A Trie node
struct Trie
{
	int isLeaf;	// 1 when node is the end of a key
	struct Trie* character[CHAR_SIZE];
};

static double now_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec * 1000.0 + (double)ts.tv_nsec * 1e-6;
}

// Function that returns a new Trie node
static struct Trie* getNewTrieNode()
{
	struct Trie* node = (struct Trie*)malloc(sizeof(struct Trie));
	node->isLeaf = 0;
	for (int i = 0; i < CHAR_SIZE; i++)
		node->character[i] = NULL;

	return node;
}

// Iterative function to insert a string in Trie
static void insert(struct Trie *head, char* str)
{
	// start from root node
	struct Trie* curr = head;
	while (*str)
	{
		// create a new node if path doesn't exists
		if (curr->character[*str - 'a'] == NULL)
			curr->character[*str - 'a'] = getNewTrieNode();

		// go to next node
		curr = curr->character[*str - 'a'];

		// move to next character
		str++;
	}

	// mark current node as leaf
	curr->isLeaf = 1;
}

// Iterative function to search a string in Trie. It returns 1
// if the string is found in the Trie, else it returns 0
static int search(struct Trie* head, char* str)
{
	// return 0 if Trie is empty
	if (head == NULL)
		return 0;

	struct Trie* curr = head;
	while (*str)
	{
		// go to next node
		curr = curr->character[*str - 'a'];

		// if string is invalid (reached end of path in Trie)
		if (curr == NULL)
			return 0;

		// move to next character
		str++;
	}

	// if current node is a leaf and we have reached the
	// end of the string, return 1
	return curr->isLeaf;
}

// returns 1 if given node has any children
static int haveChildren(struct Trie* curr)
{
	for (int i = 0; i < CHAR_SIZE; i++)
		if (curr->character[i])
			return 1;	// child found

	return 0;
}

// Recursive function to delete a string in Trie
static int deletion(struct Trie **curr, char* str)
{
	// return if Trie is empty
	if (*curr == NULL)
		return 0;

	// if we have not reached the end of the string
	if (*str)
	{
		// recur for the node corresponding to next character in
		// the string and if it returns 1, delete current node
		// (if it is non-leaf)
		if (*curr != NULL && (*curr)->character[*str - 'a'] != NULL &&
			deletion(&((*curr)->character[*str - 'a']), str + 1) &&
			(*curr)->isLeaf == 0)
		{
			if (!haveChildren(*curr))
			{
				free(*curr);
				(*curr) = NULL;
				return 1;
			}
			else {
				return 0;
			}
		}
	}

	// if we have reached the end of the string
	if (*str == '\0' && (*curr)->isLeaf)
	{
		// if current node is a leaf node and don't have any children
		if (!haveChildren(*curr))
		{
			free(*curr); // delete current node
			(*curr) = NULL;
			return 1; // delete non-leaf parent nodes
		}

		// if current node is a leaf node and have children
		else
		{
			// mark current node as non-leaf node (DON'T DELETE IT)
			(*curr)->isLeaf = 0;
			return 0;	   // don't delete its parent nodes
		}
	}

	return 0;
}

static struct Trie* build_trie(const char keys[][MAX_LEN], int n, long long *found) {
    struct Trie* head = getNewTrieNode();
    for (int i = 0; i < n; i++)
        insert(head, (char *)keys[i]);
    *found = 0;
    for (int i = 0; i < n; i++)
        *found += search(head, (char *)keys[i]);
    return head;
}

int main()
{
    static char keys[NKEYS][MAX_LEN];
    static char absent[NABSENT][MAX_LEN];
    unsigned int rng = 0x7A1ECA7Eu;

    double t0 = now_ms();
    long long checksum = 0;
    for (int round = 0; round < ROUNDS; round++) {
        rng = rng * 1103515245u + 12345u;           /* new key set per round */
        for (int i = 0; i < NKEYS; i++) {
            int len = 5 + (int)((rng >> 9) % 7u);   /* 5..11 letters */
            for (int j = 0; j < len; j++) {
                rng = rng * 1664525u + 1013904223u;
                keys[i][j] = (char)('a' + (int)((rng >> 16) % 26u));
            }
            keys[i][len] = '\0';
        }
        for (int i = 0; i < NABSENT; i++) {
            /* an absent key: copy a real key and change its last letter, so
             * it shares a long prefix with keys that do exist */
            int j;
            for (j = 0; keys[i][j] != '\0'; j++)
                absent[i][j] = keys[i][j];
            absent[i][j - 1] = (char)('a' + (int)((keys[i][j - 1] - 'a' + 1 + round) % 26));
            absent[i][j] = '\0';
        }

        long long found;
        struct Trie* head = build_trie(keys, NKEYS, &found);
        long long absent_hits = 0;
        for (int i = 0; i < NABSENT; i++)
            absent_hits += search(head, absent[i]);

        for (int i = 0; i < NKEYS; i += 2)
            deletion(&head, keys[i]);

        long long found_after = 0;
        for (int i = 0; i < NKEYS; i++)
            found_after += search(head, keys[i]);
        for (int i = 0; i < NKEYS; i += 2)
            absent_hits += search(head, keys[i]);

        checksum += (found + found_after) * (round + 2) + absent_hits + (head != NULL);
        for (int i = 1; i < NKEYS; i += 2)
            deletion(&head, keys[i]);
        checksum += (head == NULL);               /* the trie releases completely */
    }
    double elapsed = now_ms() - t0;

    printf("%lld %.3f\n", checksum, elapsed);
    return 0;
}
