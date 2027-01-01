#include "base.h"

#include <stdlib.h>
#include <string.h>

void* allocate(size_t count, size_t size, bool clear) {
  if (count > SIZE_MAX / size) __builtin_trap();
  void* block = clear ? calloc(count, size) : malloc(count * size);
  if (!block && count) __builtin_trap();
  return block;
}

void release(void* slot) {
  void* block;
  memcpy(&block, slot, sizeof(block));
  free(block);
}

Array* array_new(unsigned size, unsigned capacity) {
  Array* array = ZERO(Array, 1);
  array->size = size;
  array->capacity = capacity;
  if (capacity) array->data = allocate(capacity, size, false);
  return array;
}

void array_push(Array* array, const void* item) {
  if (array->len == array->capacity) {
    if (array->capacity > SIZE_MAX / array->size / 2) __builtin_trap();
    array->capacity = array->capacity ? 2 * array->capacity : 4;
    array->data = realloc(array->data, array->capacity * array->size);
    if (!array->data) __builtin_trap();
  }
  size_t offset = array->size * array->len++;
  memcpy(( char* )array->data + offset, item, array->size);
}

void array_free(Array* array) {
  free(array->data);
  free(array);
}

void release_array(Array** slot) {
  array_free(*slot);
}

List* prepend(List* next, void* data) {
  List* link = ALLOC(List, 1);
  link->next = next;
  link->data = data;
  return link;
}

void free_list(List* list) {
  while (list) {
    List* next = list->next;
    free(list);
    list = next;
  }
}

void stable_sort(void* data, size_t count, size_t size, Compare compare) {
  if (count < 2) return;
  AUTO_FREE char* scratch = allocate(count, size, false);
  char *src = data, *dst = scratch;
  for (size_t step = 1; step < count; step *= 2) {
    for (size_t start = 0; start < count; start += 2 * step) {
      size_t mid = MIN(start + step, count), end = MIN(start + 2 * step, count);
      size_t i = start, j = mid;
      for (size_t k = start; k < end; ++k) {
        bool left = j == end;
        if (!left && i < mid) left = compare(src + i * size, src + j * size) <= 0;
        size_t index = left ? i++ : j++;
        memcpy(dst + k * size, src + index * size, size);
      }
    }
    char* swap = src;
    src = dst;
    dst = swap;
  }
  if (src != data) memcpy(data, src, count * size);
}

bool invert(Matrix* m) {
  Matrix a = *m;
  double det = a.xx * a.yy - a.xy * a.yx;
  if (!det) return false;
  m->xx = a.yy / det;
  m->xy = -a.xy / det;
  m->yx = -a.yx / det;
  m->yy = a.xx / det;
  m->x0 = -(m->xx * a.x0 + m->xy * a.y0);
  m->y0 = -(m->yx * a.x0 + m->yy * a.y0);
  return true;
}

void seed_random(Random* rng, uint32_t seed) {
  rng->index = 624;
  rng->values[0] = seed;
  for (int i = 1; i < 624; ++i) {
    uint32_t prev = rng->values[i - 1];
    rng->values[i] = 1812433253u * (prev ^ (prev >> 30)) + i;
  }
}

static uint32_t draw(Random* rng) {
  uint32_t* words = rng->values;
  if (rng->index == 624) {
    for (int i = 0; i < 624; ++i) {
      uint32_t x = (words[i] & 0x80000000u) | (words[(i + 1) % 624] & 0x7fffffffu);
      uint32_t twist = x & 1 ? 0x9908b0dfu : 0;
      words[i] = words[(i + 397) % 624] ^ (x >> 1) ^ twist;
    }
    rng->index = 0;
  }
  uint32_t x = words[rng->index++];
  x ^= x >> 11;
  x ^= (x << 7) & 0x9d2c5680u;
  x ^= (x << 15) & 0xefc60000u;
  return x ^ (x >> 18);
}

unsigned pick(Random* rng, unsigned bound) {
  uint32_t max = UINT32_MAX - ((UINT64_C(1) << 32) % bound);
  uint32_t n = draw(rng);
  while (n > max) n = draw(rng);
  return n % bound;
}

double fraction(Random* rng) {
  double value = 1;
  while (value >= 1) {
    double low = draw(rng) * 0x1p-32;
    value = (draw(rng) + low) * 0x1p-32;
  }
  return value;
}
