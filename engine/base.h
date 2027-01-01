#pragma once

#include <float.h>
#include <limits.h>
#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>

#define MIN(a, b) ((a) < (b) ? (a) : (b))
#define MAX(a, b) ((a) > (b) ? (a) : (b))
#define CLAMP(x, lo, hi) MIN(MAX(x, lo), hi)
#define ALLOC(type, n) allocate(n, sizeof(type), false)
#define ZERO(type, n) allocate(n, sizeof(type), true)
#define AUTO_FREE __attribute__((cleanup(release)))
#define AUTO_ARRAY __attribute__((cleanup(release_array))) Array*
#define at_index(a, type, i) ((( type* )(a)->data)[i])
#define append(a, value) array_push(a, &(value))
#define sort_array(a, cmp) stable_sort((a)->data, (a)->len, (a)->size, cmp)

typedef struct {
  double x, y;
} Vertex;

typedef struct {
  double xx, yx, xy, yy, x0, y0;
} Matrix;

typedef struct {
  void* data;
  unsigned len, capacity, size;
} Array;

typedef struct List {
  void* data;
  struct List* next;
} List;

typedef struct {
  uint32_t values[624];
  int index;
} Random;

typedef int (*Compare)(const void*, const void*);

/// Reserve storage for a typed buffer, trapping on overflow or exhaustion.
/// The worker owns the entire WebAssembly instance for one layout or reroute.
void* allocate(size_t count, size_t size, bool clear);
/// Free a temporary buffer on leaving its scope.
/// The cleanup attribute passes the address of the pointer.
void release(void* slot);
/// Set up a growable array of fixed-size items.
/// A zero capacity defers allocation until the first append.
Array* array_new(unsigned size, unsigned capacity);
/// Copy an item into the next slot.
/// Expand capacity geometrically for long runs.
void array_push(Array* array, const void* item);
/// Release an array and its storage.
/// Elements belong to the owning graph.
void array_free(Array* array);
/// Release a scoped array through its pointer.
/// Use with AUTO_ARRAY for routing scratch space.
void release_array(Array** slot);
/// Add a reference to the head of a list.
/// The caller owns the referenced crossing.
List* prepend(List* next, void* data);
/// Release links removed during crossing resolution.
/// Leave the referenced crossings intact.
void free_list(List* list);
/// Sort records without changing the order of tied tracks.
/// The same lane order must be used on every target.
void stable_sort(void* data, size_t count, size_t size, Compare compare);
/// Invert a crossing footprint for the canvas transform.
/// Reject singular matrices.
bool invert(Matrix* m);
/// Seed MT19937 with the same project size used in Chalk.
/// Each layout pass owns its own random sequence.
void seed_random(Random* rng, uint32_t seed);
/// Return an unbiased index below the requested bound.
/// Match the draw order used by GLib's integer ranges.
unsigned pick(Random* rng, unsigned bound);
/// Generate a value in the half-open unit interval.
/// Combine two draws in GLib order for reproducible placement.
double fraction(Random* rng);
