#include "worker.h"
#include "internal.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

// Sparse paths use one tree per provider. In crowded regions, exits
// records the occupied directions and users counts traffic on each lane.
typedef struct {
  int pad, nearby, net, next, length;
  int visit, previous, cost, priority, slot, approach;
  uint8_t lanes, diagonals, direction, run;
  uint8_t exits, capacity, parallel[4], outlet;
  unsigned users[4];
  uint8_t slots, room[8];
  bool split;
} Cell;

typedef struct {
  int width, height, size, visit;
  bool refine, trunk, fine;
  int dx[8], dy[8], step[8];
  int junction[256], reach[2];
  int* heap;
  Array* sites;
  Cell* cells;
  double left, top, pitch;
} Board;

// Reserve the sparse trees first, nearest pins first within each tree.
// Seed the dense network with long trunks for shorter links to reuse.
static int order(const void* first, const void* second) {
  const CodeTrace *a = first, *b = second;
  if (a->load != b->load) return a->load - b->load;
  if (a->load && a->length != b->length) return a->length > b->length ? -1 : 1;
  if (a->span != b->span) return a->span < b->span ? -1 : 1;
  if (a->from != b->from) return a->from - b->from;
  if (a->length != b->length) return a->length < b->length ? -1 : 1;
  return a->to - b->to;
}

double code_nodes_radius(CodeFile* file) {
  return .84 * file->radius;
}

CodeRoutes* code_nodes_routes_new(CodeGraph* graph) {
  CodeRoutes* routes = ZERO(CodeRoutes, 1);
  routes->count = graph->count;
  routes->pads = ALLOC(CodePoint, graph->count);
  routes->radii = ALLOC(double, graph->count);
  routes->traces = ZERO(CodeTrace, graph->links);
  routes->contacts = array_new(sizeof(CodeTrace), 0);
  routes->shadows = array_new(sizeof(CodeShadow), 0);
  routes->points = array_new(sizeof(CodePoint), 0);
  AUTO_FREE double* spans = ZERO(double, graph->count);
  for (int i = 0; i < graph->count; ++i) {
    CodeFile* file = graph->files + i;
    // The outermost return bend must still start inside the circle.
    double radius = code_nodes_radius(file);
    unsigned degree = file->imports->len + file->users->len;
    unsigned ports = floor(3.2 * radius / CODE_LANE_PITCH);
    // The chord of one 45-degree sector is the width available to a bundle.
    // Only constrain a pad if its connections could spill into the next sector.
    unsigned slots = floor(2 * radius * sin(M_PI / 8) / CODE_LANE_PITCH);
    CodePoint pad = {.x = file->x, .y = file->y, .ports = ports};
    if (degree > slots) pad.slots = slots;
    routes->pads[i] = pad;
    routes->radii[i] = radius + (file->entry ? 8 : 5) * CODE_LANE_PITCH;
    for (unsigned j = 0; j < file->imports->len; ++j) {
      CodeLink link = at_index(file->imports, CodeLink, j);
      CodeFile* dep = link.file;
      CodeTrace trace = {.from = dep - graph->files, .to = i, .pair = link.implementation};
      trace.length = hypot(file->x - dep->x, file->y - dep->y);
      double gap = trace.length - radius - code_nodes_radius(dep);
      double limit = trace.pair ? CODE_PAIR_GAP : CODE_LEAF_GAP;
      bool leaf = degree == 1 || dep->imports->len + dep->users->len == 1;
      if ((trace.pair || leaf) && gap <= limit) {
        append(routes->contacts, trace);
        continue;
      }
      // Long runs between quiet endpoints can still join a passing bundle.
      bool long_run = !leaf && trace.length >= 12 * CODE_PITCH;
      trace.load = file->busy || dep->busy || long_run;
      routes->traces[routes->links++] = trace;
      spans[trace.from] += trace.length;
    }
  }
  for (int i = 0; i < routes->links; ++i) {
    CodeTrace* trace = routes->traces + i;
    trace->span = spans[trace->from];
  }
  return routes;
}

static int pad_cell(Board* board, CodePoint pad) {
  int x = round((pad.x - board->left) / board->pitch);
  int y = round((pad.y - board->top) / board->pitch);
  return y * board->width + x;
}

static CodePoint point(Board* board, int index) {
  double x = board->left + index % board->width * board->pitch;
  double y = board->top + index / board->width * board->pitch;
  return (CodePoint){.x = x, .y = y};
}

static void reserve(Board* board, CodePoint p, double radius, int pad) {
  int center = pad_cell(board, p);
  board->cells[center].slots = p.slots;
  int margin = ceil((radius + 32 * CODE_LANE_PITCH) / board->pitch);
  margin = MIN(margin, 12);
  for (int dx = -margin; dx <= margin; ++dx) {
    for (int dy = -margin; dy <= margin; ++dy) {
      int at = center + dy * board->width + dx;
      CodePoint q = point(board, at);
      Cell* cell = board->cells + at;
      double clearance = (hypot(p.x - q.x, p.y - q.y) - radius) / CODE_LANE_PITCH;
      if (clearance < 0) {
        cell->pad = pad;
        continue;
      }
      // Project each circle onto the normal of every passing track. Store
      // both sides in half-lanes so a diagonal cannot slip between cells.
      for (int d = 0; d < 4; ++d) {
        double ux = board->dx[d], uy = board->dy[d];
        double along = ux * (p.x - q.x) + uy * (p.y - q.y);
        if (fabs(along) > .5 * board->pitch * (1 + d % 2) + .001) continue;
        double side = ux * (p.y - q.y) - uy * (p.x - q.x);
        double distance = fabs(side) / (d % 2 ? M_SQRT2 : 1);
        int room = MAX(1, floor(2 * (distance - radius) / CODE_LANE_PITCH) + 5);
        uint8_t* limit = cell->room + d + (side > 0 ? 4 : 0);
        if (!*limit || room < *limit) *limit = MIN(room, 255);
      }
      // A trunk needs space on both sides, including at a rounded bend.
      if (clearance > 10) continue;
      int capacity = 5 + 2 * clearance;
      if (cell->capacity && capacity >= cell->capacity) continue;
      cell->capacity = capacity;
      cell->nearby = pad > 0 ? center : -1;
    }
  }
}

static void prepare(Board* board, CodeRoutes* routes) {
  double right = -DBL_MAX, bottom = -DBL_MAX;
  board->left = board->top = DBL_MAX;
  for (int i = 0; i < routes->count; ++i) {
    CodePoint p = routes->pads[i];
    board->left = MIN(board->left, p.x);
    board->top = MIN(board->top, p.y);
    right = MAX(right, p.x);
    bottom = MAX(bottom, p.y);
  }
  board->left = floor(board->left / CODE_PITCH) * CODE_PITCH;
  board->top = floor(board->top / CODE_PITCH) * CODE_PITCH;
  double w = right - board->left, h = bottom - board->top;
  // Coarsen the grid on very large or very wide maps to bound memory.
  board->pitch = MAX(CODE_PITCH, sqrt(w * h / 1800000.));
  board->pitch = MAX(board->pitch, MAX(w, h) / 60000);
  board->reach[0] = ceil(22 * CODE_LANE_PITCH / board->pitch);
  board->reach[1] = ceil(22 * CODE_LANE_PITCH * M_SQRT2 / board->pitch);
  board->left -= 12 * board->pitch;
  board->top -= 12 * board->pitch;
  board->width = ceil(w / board->pitch) + 25;
  board->height = ceil(h / board->pitch) + 25;
  int count = board->width * board->height;
  for (int d = 0; d < 8; ++d) board->step[d] = board->dx[d] + board->width * board->dy[d];
  for (int mask = 1; mask < 256; ++mask) {
    int degree = __builtin_popcount(mask);
    if (degree == 2 && (mask >> 4) != (mask & 15)) board->junction[mask] = 18;
    if (degree == 3) board->junction[mask] = 35;
    if (degree >= 4) board->junction[mask] = 90 + 500 * (degree - 3);
    // Prefer a straight crossing to several turns in the same junction.
    if (degree == 4 && (mask >> 4) == (mask & 15)) board->junction[mask] = 230;
  }
  board->cells = ZERO(Cell, count);
  board->heap = ALLOC(int, count + 1);
  // Protect the connector between paired bubbles from crossing tracks.
  for (unsigned i = 0; i < routes->contacts->len; ++i) {
    CodeTrace t = at_index(routes->contacts, CodeTrace, i);
    if (!t.pair || !t.length) continue;
    CodePoint a = routes->pads[t.from], b = routes->pads[t.to];
    double mid = .5 + (routes->radii[t.from] - routes->radii[t.to]) / (2 * t.length);
    CodePoint joint = {.x = a.x + (b.x - a.x) * mid, .y = a.y + (b.y - a.y) * mid};
    reserve(board, joint, 9 * CODE_LANE_PITCH, -1);
  }
  for (int i = 0; i < routes->count; ++i) {
    reserve(board, routes->pads[i], routes->radii[i], i + 1);
  }
}

// Indexed binary heap. Generation stamps avoid clearing the grid per trace.
static void slot(Board* board, int index, int cell) {
  board->heap[index] = cell;
  board->cells[cell].slot = index;
}

static void push(Board* board, int index, int priority) {
  Cell* cell = board->cells + index;
  int i = cell->slot;
  if (!i) i = ++board->size;
  cell->priority = priority;
  while (i > 1) {
    int parent = board->heap[i / 2];
    if (board->cells[parent].priority <= priority) break;
    slot(board, i, parent);
    i /= 2;
  }
  slot(board, i, index);
}

static int pop(Board* board) {
  int first = board->heap[1], last = board->heap[board->size--];
  int i = 1;
  while (2 * i <= board->size) {
    int j = 2 * i;
    if (j < board->size) {
      int left = board->heap[j], right = board->heap[j + 1];
      if (board->cells[right].priority < board->cells[left].priority) ++j;
    }
    if (board->cells[last].priority <= board->cells[board->heap[j]].priority) break;
    slot(board, i, board->heap[j]);
    i = j;
  }
  slot(board, i, last);
  board->cells[first].slot = -1;
  return first;
}

// Aim at a reachable branch when it saves wire. Charge for the remaining
// distance along the trunk so a short connection won't take a long detour.
static int aim(Board* board, int start, int goal) {
  int sx = start % board->width, sy = start / board->width;
  int target = goal, best = INT_MAX;
  unsigned stride = 1 + board->sites->len / 1024;
  for (unsigned i = 0; i <= board->sites->len; i += stride) {
    int site = i ? at_index(board->sites, int, i - 1) : goal;
    int x = abs(sx - site % board->width), y = abs(sy - site / board->width);
    int cost = 10 * MAX(x, y) + 4 * MIN(x, y);
    if (i) cost += board->cells[site].length * 4 / 10;
    if (cost >= best) continue;
    best = cost;
    target = site;
  }
  return target;
}

static int traffic(Board* board, int at, int d) {
  if (!(board->cells[at].exits & (1 << d))) return 0;
  if (d >= 4) at += board->step[d];
  return board->cells[at].users[d % 4];
}

// Price the change to the whole drawing. A new lane costs ink once,
// plus a smaller length charge for each dependency using it. Branches
// and crossings are charged by the change in the incident directions.
static int lane_cost(Board* board, int here, int prev, int d, int* approach, int run) {
  Cell* cell = board->cells + here;
  bool shared = cell->exits & (1 << d);
  int base = d < 4 ? here : here + board->step[d];
  Cell* track = board->cells + base;
  int crossing = board->refine ? 60 : 48;
  // Adding a lane to an existing bridge costs less than opening a new crossing.
  if (shared) crossing /= 3;
  int cost = d % 2 ? 15 : 11;
  if (board->refine) cost += d % 2 ? 17 : 12;
  int change = prev < 0 ? 0 : (d - prev + 12) % 8 - 4;
  int turn = abs(change);
  cost += 235 * turn * turn;
  // A reserved arm already has room to carry the whole bundle.
  if (cell->outlet || board->cells[here + board->step[d]].outlet) {
    int load = track->users[d % 4];
    return cost + MAX(0, load - 12) * 8;
  }
  if (shared) {
    int load = track->users[d % 4];
    Cell* next = board->cells + here + board->step[d];
    int slots = cell->slots ? cell->slots : next->slots;
    // Overflow can borrow space from a neighboring approach until both are full.
    if (slots) {
      int at = cell->slots ? here : here + board->step[d];
      int dir = cell->slots ? d : d ^ 4;
      int left = traffic(board, at, (dir + 1) % 8), right = traffic(board, at, (dir + 7) % 8);
      int excess = MAX(0, load - slots + 1);
      int overlap = MAX(0, load + MAX(left, right) - 2 * slots + 1);
      cost += 160 * excess + 6400 * overlap;
    }
    // Prefer a common trunk over several pairs. Beyond ten lanes
    // the cost of fitting the bundle around obstacles takes over.
    if (load < 10) cost += 96 / (load * load + 1);
    int excess = CLAMP(load - 12, 0, 26);
    cost += excess * excess / 2;
    if (load >= 18) cost += 20 * (load - 17);
    if (!cell->pad && cell->capacity && load >= cell->capacity) {
      cost += 64 * (load - cell->capacity + 1);
    }
  } else {
    cost += d % 2 ? 188 : 134;
  }
  if (!shared && !cell->pad) cost += MIN(60, 6 * track->parallel[d % 4]);
  // Opposite diagonals meet halfway between cells. Charge every trace
  // in the crossing bundle, even when reusing an existing lane.
  if (d % 2) {
    int other = here + board->dx[d];
    if (d >= 4) other += board->step[d ^ 2];
    unsigned count = board->cells[other].users[(d ^ 2) % 4];
    if (count) cost += (shared ? 0 : 280) + crossing * count;
  }
  if (prev < 0) return cost;
  // A trace entering and leaving on opposite sides of a straight trunk
  // crosses its through lanes. Remember the entry side and the narrowest
  // width it has followed. Each tee considered alone would look free.
  if (board->refine) {
    int side = *approach;
    if (cell->pad) side = 0;
    if (change * side < 0) cost += 270 * MIN(abs(side), traffic(board, here, prev));
    int load = cell->pad ? 0 : ( int )track->users[d % 4];
    if (turn && load) {
      int through = MIN(load, traffic(board, here, d ^ 4));
      *approach = change > 0 ? through : -through;
    } else {
      *approach = CLAMP(side, -load, load);
    }
  }
  if (turn && cell->pad > 0) cost += 380;
  if (turn && !cell->pad) {
    // When the inside of a corner already carries a through road,
    // a branch has to cut across those lanes before it can join.
    int a = traffic(board, here, prev ^ 4);
    int b = traffic(board, here, d);
    int width = MAX(a, b);
    // Follow a clean bend as a unit. Avoid adding another exit to a fork.
    int exits = __builtin_popcount(cell->exits);
    if (a && shared && exits == 2) cost -= 165;
    if (!shared && exits > 2) cost += 300;
    // Leave room for both bends and the outermost lane of each turn.
    if (run < 5) cost += (5 - run) * (42 + MIN(width, 14) * 13);
    // A wide trunk would repeat a short zigzag across every lane.
    bool shared_trunk = a && shared && board->trunk;
    if (run < 5 && shared_trunk) cost += (5 - run) * 240;
    if (run <= 2 && board->refine) cost += (3 - run) * (110 + 35 * width);
    int incoming = traffic(board, here, prev), outgoing = traffic(board, here, d ^ 4);
    int across = MIN(a, incoming) + MIN(b, outgoing);
    cost += 60 * across;
    if (turn > 1 && (across || exits > 2)) cost += 2800;
  }
  if (!cell->pad) {
    int mask = cell->exits | (1 << (prev ^ 4)) | (1 << d);
    cost += board->junction[mask] - board->junction[cell->exits];
    // At a straight crossing each line uses one exit in each half.
    // Count just the positive directions to avoid charging twice.
    if ((mask >> 4) == (mask & 15)) {
      if (turn) cost += 95;
      for (int j = 0; j < 4; ++j) {
        if (j != d % 4) cost += crossing * cell->users[j];
      }
    }
    if (cell->lanes) cost += 160;
  }
  return cost;
}

static int branch_cost(Board* board, int here, int d, int goal, int net, bool clear) {
  Cell* cell = board->cells + here;
  int cost = d % 2 ? 14 : 10;
  bool start = cell->previous < 0;
  if (!start && cell->direction != d) {
    int turn = abs(cell->direction - d);
    cost += 20 + 14 * MIN(turn, 8 - turn);
    if (cell->pad) cost += 12;
  }
  int next = here + board->step[d];
  Cell* dest = board->cells + next;
  // Prefer a distinct tee on a straight run to a four-way junction
  // that could be mistaken for an unrelated crossing.
  if (dest->net == net && (dest->lanes & (dest->lanes - 1))) cost += 48;
  if (next != goal && dest->lanes && dest->net != net) {
    if (clear && (!dest->pad || !start)) return -1;
    if (dest->pad) {
      cost += 17;
    } else {
      cost += (dest->lanes & (1 << (d % 4))) ? 350 : 78;
    }
  }
  if (!(d % 2)) return cost;
  // Opposite diagonals meet halfway between grid points.
  int corner = MIN(here, next) - (d % 4 == 3);
  if (!(board->cells[corner].diagonals & (1 << ((d + 2) % 4)))) return cost;
  return clear ? -1 : cost + 70;
}

// Weighted A* on the eight compass directions. Short diagonals bevel corners,
// and the turn cost keeps long runs straight through busy areas.
static int connect_trace(
  Board* board, CodeTrace* route, int start, int goal, int target, int limit, int weight) {
  bool clear = weight == 10;
  int net = route->load ? board->cells[goal].pad : route->from + 1;
  int max_length = ceil(15 * route->length / board->pitch) + 32;
  int gx = target % board->width, gy = target / board->width;
  int vx = goal % board->width - start % board->width;
  int vy = goal / board->width - start / board->width;
  board->size = 0;
  Cell* root = board->cells + start;
  root->cost = root->slot = root->approach = 0;
  if (route->load) root->length = root->run = 0;
  root->visit = ++board->visit;
  root->previous = -1;
  push(board, start, 0);
  while (board->size && limit-- > 0) {
    int here = pop(board);
    Cell* cell = board->cells + here;
    if (here == goal || (!route->load && cell->net == net)) return here;
    int x = here % board->width, y = here / board->width;
    for (int d = 0; d < 8; ++d) {
      if (board->fine && here != start) {
        int turn = abs(d - cell->direction);
        if (turn > 1 && turn < 7) continue;
      }
      int nx = x + board->dx[d], ny = y + board->dy[d];
      if (nx < 0 || nx >= board->width) continue;
      if (ny < 0 || ny >= board->height) continue;
      int next = ny * board->width + nx;
      Cell* dest = board->cells + next;
      if (cell->outlet && !(cell->outlet & (1 << d))) continue;
      if (dest->outlet && !(dest->outlet & (1 << (d ^ 4)))) continue;
      if (dest->pad && dest->pad != route->from + 1 && dest->pad != route->to + 1) continue;
      if (dest->visit == board->visit && dest->slot < 0) continue;
      if (route->load && weight < 80) {
        // Inside a pad, the lanes keep the spoke they entered on.
        // Reject tangential approaches before they consume a search cell.
        bool constrained = cell->pad == net ? board->cells[goal].slots : root->slots;
        bool inside = cell->pad > 0 && here != start;
        if (constrained && inside && d != cell->direction) continue;
        bool entering = dest->pad == net && board->cells[goal].slots;
        if (entering && (gx - x) * board->dy[d] != (gy - y) * board->dx[d]) continue;
      }
      // Start on the facing side. Refinement can use another exit to avoid a dogleg.
      bool facing = !board->refine && weight < 80 && cell->pad != dest->pad;
      if (facing && board->dx[d] * vx + board->dy[d] * vy <= 0) continue;
      int dx = abs(nx - gx), dy = abs(ny - gy);
      int distance = cell->length + (d % 2 ? 14 : 10);
      int cost, approach = cell->approach;
      if (route->load) {
        // Limit detours to 50% plus a few steps for escaping the pad.
        int remaining = 10 * MAX(dx, dy) + 4 * MIN(dx, dy);
        if (weight < 80 && distance + remaining > max_length) continue;
        int prev = here == start ? -1 : cell->direction;
        cost = lane_cost(board, here, prev, d, &approach, cell->run);
      } else {
        cost = branch_cost(board, here, d, goal, net, clear);
        if (cost < 0) continue;
      }
      cost += cell->cost;
      if (dest->visit == board->visit && dest->cost <= cost) continue;
      if (dest->visit != board->visit) dest->slot = 0;
      dest->cost = cost;
      dest->approach = approach;
      dest->previous = here;
      dest->run = here == start || cell->direction != d ? 1 : MIN(5, cell->run + 1);
      dest->direction = d;
      dest->visit = board->visit;
      if (route->load) dest->length = distance;
      int estimate = weight * MAX(dx, dy) + weight * MIN(dx, dy) * 4 / 10;
      push(board, next, cost + estimate);
    }
  }
  return -1;
}

// Mark the occupied segments before connecting the next file.
static void record(Board* board, CodeTrace* trace, int join, int goal) {
  trace->joined = true;
  int at = join;
  if (join == goal) board->cells[join].length = 0;
  int steps = 0;
  for (int prev = board->cells[at].previous; prev >= 0; prev = board->cells[at].previous) {
    Cell* cell = board->cells + prev;
    cell->next = at;
    cell->length = board->cells[at].length + (cell->direction % 2 ? 14 : 10);
    if (!cell->pad && ++steps % 3 == 0) append(board->sites, prev);
    at = prev;
  }
  int net = trace->from + 1;
  while (at != goal) {
    Cell* cell = board->cells + at;
    int next = cell->next;
    cell->net = net;
    int step = next - at;
    int lane = 0;
    if (abs(step) == board->width + 1) lane = 1;
    if (abs(step) == board->width) lane = 2;
    if (abs(step) == board->width - 1) lane = 3;
    if (lane % 2) {
      int corner = MIN(at, next) - (lane == 3);
      board->cells[corner].diagonals |= 1 << lane;
    }
    cell->lanes |= 1 << lane;
    board->cells[next].lanes |= 1 << lane;
    at = next;
  }
}

static void vertex(Board* board, CodeRoutes* routes, int at) {
  board->cells[at].split = true;
  CodePoint p = point(board, at);
  append(routes->points, p);
}

// Save the bends before the next provider reuses the tree.
static void emit_tree(Board* board, CodeRoutes* routes, CodeTrace* tree, int count) {
  for (int i = 0; i < count; ++i) {
    CodeTrace* t = tree + i;
    if (!t->joined) continue;
    t->start = routes->points->len;
    int at = pad_cell(board, routes->pads[t->to]);
    int goal = pad_cell(board, routes->pads[t->from]);
    int step = 0;
    while (at != goal) {
      int next = board->cells[at].next;
      if (next - at != step) vertex(board, routes, at);
      step = next - at;
      at = next;
    }
    vertex(board, routes, goal);
    t->count = routes->points->len - t->start;
  }
}

// A nearby parallel run should either share this track or leave a clear
// gap. Count each occupied track once, regardless of its bundle width.
static void mark_parallel(Board* board, int base, int lane, int delta) {
  int stride = lane == 0 ? board->width : 1;
  int pos = lane == 0 ? base / board->width : base % board->width;
  int limit = lane == 0 ? board->height : board->width;
  int reach = board->reach[lane % 2];
  for (int j = 1; j <= reach; ++j) {
    int amount = (reach + 1 - j) * delta;
    if (pos >= j) board->cells[base - j * stride].parallel[lane] += amount;
    if (pos + j < limit) board->cells[base + j * stride].parallel[lane] += amount;
  }
}

// Count each undirected step at one of its endpoints. Removing one
// dependency leaves every other user's path intact.
static void wire(Board* board, int start, uint8_t* path, int delta) {
  int at = start;
  for (; *path < 8; ++path) {
    int d = *path, next = at + board->step[d];
    Cell* a = board->cells + at;
    Cell* b = board->cells + next;
    int base = d < 4 ? at : next;
    int lane = d % 4;
    unsigned* users = &board->cells[base].users[lane];
    if (delta > 0) {
      if (++*users == 1) mark_parallel(board, base, lane, 1);
      a->exits |= 1 << d;
      b->exits |= 1 << (d ^ 4);
    } else if (--*users == 0) {
      mark_parallel(board, base, lane, -1);
      a->exits &= ~(1 << d);
      b->exits &= ~(1 << (d ^ 4));
    }
    at = next;
  }
}

static int path_cost(Board* board, int start, uint8_t* path) {
  int cost = 0, prev = -1, approach = 0, run = 0;
  for (; *path < 8; ++path) {
    cost += lane_cost(board, start, prev, *path, &approach, run);
    run = prev == *path ? run + 1 : 1;
    start += board->step[*path];
    prev = *path;
  }
  return cost;
}

static uint8_t* steps(Board* board, int goal, bool reverse) {
  int n = 0;
  for (int i = goal; board->cells[i].previous >= 0; i = board->cells[i].previous) ++n;
  uint8_t* path = ALLOC(uint8_t, n + 1);
  path[n] = 8;
  for (int i = goal, k = 0; k < n; i = board->cells[i].previous, ++k) {
    int d = board->cells[i].direction;
    int index = reverse ? k : n - 1 - k;
    path[index] = reverse ? d ^ 4 : d;
  }
  return path;
}

static void emit_path(Board* board, CodeRoutes* routes, CodeTrace* trace, uint8_t* path, int at) {
  trace->start = routes->points->len;
  CodePoint a = routes->pads[trace->to], b = routes->pads[trace->from];
  if (a.trunk && !board->fine) vertex(board, routes, pad_cell(board, a));
  vertex(board, routes, at);
  for (int i = 0; path[i] < 8; ++i) {
    at += board->step[path[i]];
    if (path[i + 1] != path[i]) vertex(board, routes, at);
  }
  if (b.trunk && !board->fine) vertex(board, routes, pad_cell(board, b));
  trace->count = routes->points->len - trace->start;
}

// A remote hub with most of its traffic on one side gets one trunk
// across the empty space. The nearest other pad bounds the run, leaving
// room for the lanes to separate before they reach the project.
static int* trunk_gates(Board* board, CodeRoutes* routes) {
  typedef struct {
    double x, y, nearest;
    unsigned lanes;
  } Flow;
  AUTO_FREE Flow* flow = ZERO(Flow, routes->count);
  for (int i = 0; i < routes->count; ++i) flow[i].nearest = DBL_MAX;
  int* gates = ALLOC(int, routes->count);
  for (int i = 0; i < routes->links; ++i) {
    CodeTrace* t = routes->traces + i;
    if (t->length < .01) continue;
    CodePoint a = routes->pads[t->from], b = routes->pads[t->to];
    double x = (b.x - a.x) / t->length, y = (b.y - a.y) / t->length;
    flow[t->from].x += x;
    flow[t->from].y += y;
    flow[t->from].nearest = MIN(flow[t->from].nearest, t->length);
    ++flow[t->from].lanes;
    flow[t->to].x -= x;
    flow[t->to].y -= y;
    flow[t->to].nearest = MIN(flow[t->to].nearest, t->length);
    ++flow[t->to].lanes;
  }
  for (int i = 0; i < routes->count; ++i) {
    CodePoint p = routes->pads[i];
    Flow f = flow[i];
    int center = gates[i] = pad_cell(board, p);
    if (f.lanes < 3 || f.lanes > p.ports || hypot(f.x, f.y) < .7 * f.lanes) continue;
    double width = f.lanes * CODE_LANE_PITCH;
    double margin = MAX(8 * CODE_PITCH, 2.6 * width);
    double minimum = MAX(10 * CODE_PITCH, 2 * width);
    double reach = f.nearest;
    for (int j = 0; j < routes->count && reach >= minimum + margin; ++j) {
      if (j == i) continue;
      CodePoint q = routes->pads[j];
      double distance = hypot(q.x - p.x, q.y - p.y) - routes->radii[j];
      reach = MIN(reach, distance);
    }
    if (reach < minimum + margin) continue;
    int d = (( int )round(atan2(f.y, f.x) / M_PI_4) + 8) % 8;
    double unit = d % 2 ? M_SQRT2 : 1;
    int steps = floor((reach - margin) / (unit * board->pitch));
    int x = center % board->width + steps * board->dx[d];
    int y = center / board->width + steps * board->dy[d];
    if (x < 12 || x >= board->width - 12) continue;
    if (y < 12 || y >= board->height - 12) continue;
    int fork = center + steps * board->step[d];
    if (!steps || board->cells[fork].outlet) continue;
    // Keep the fork clear of other reserved arms and leave space to
    // turn before the next junction, even on the outside lane.
    double arm = MAX(4 * CODE_PITCH, 1.8 * width);
    int lengths[3] = {0};
    for (int k = -1; k <= 1; ++k) {
      int dir = (d + k + 8) % 8;
      int len = ceil(arm / ((dir % 2 ? M_SQRT2 : 1) * board->pitch));
      int col = x + len * board->dx[dir], row = y + len * board->dy[dir];
      if (col < 2 || col >= board->width - 2) continue;
      if (row < 2 || row >= board->height - 2) continue;
      int step = board->step[dir];
      for (int j = 1; j <= len; ++j) {
        Cell* cell = board->cells + fork + j * step;
        if (cell->pad || cell->outlet) break;
        lengths[k + 1] = j;
      }
      if (lengths[k + 1] != len) lengths[k + 1] = 0;
    }
    if (!lengths[1] || (!lengths[0] && !lengths[2])) continue;
    routes->pads[i].trunk = true;
    gates[i] = fork;
    for (int k = -1; k <= 1; ++k) {
      int len = lengths[k + 1], dir = (d + k + 8) % 8;
      if (!len) continue;
      board->cells[fork].outlet |= 1 << dir;
      for (int j = 1; j <= len; ++j) {
        Cell* cell = board->cells + fork + j * board->step[dir];
        cell->outlet = (1 << dir) | (1 << (dir ^ 4));
        if (j == len) cell->outlet |= (1 << ((dir + 1) % 8)) | (1 << ((dir + 7) % 8));
      }
    }
  }
  // Route the entire fan together, including files with just one dependency.
  for (int i = 0; i < routes->links; ++i) {
    CodeTrace* t = routes->traces + i;
    if (routes->pads[t->from].trunk || routes->pads[t->to].trunk) t->load = 1;
  }
  return gates;
}

// Rip up and reconsider one connection at a time against the current
// network. A replacement must reduce total cost, including shared ink.
static void bundle(Board* board, CodeRoutes* routes, int first, const int* gates, bool dragging) {
  int n = routes->links - first;
  AUTO_FREE uint8_t** paths = ZERO(uint8_t*, n);
  int sweeps = CLAMP(11000 / n, 1, 6);
  // A drag needs one refinement pass to price crossings against all routes.
  if (dragging) sweeps = MIN(2, sweeps);
  int visits = n > 6000 ? 3500000 : 11500000;
  // Establish shared trunks first. Once traffic counts are meaningful,
  // spend the remaining passes avoiding crossovers and long detours.
  for (int pass = 0; pass < sweeps; ++pass) {
    board->refine = pass >= (sweeps + 1) / 2;
    int improved = 0;
    for (int j = 0; j < n; ++j) {
      int i = pass % 2 ? n - j - 1 : j;
      CodeTrace* trace = routes->traces + first + i;
      int start = gates[trace->to], goal = gates[trace->from];
      board->trunk = routes->pads[trace->to].trunk || routes->pads[trace->from].trunk;
      int distance = ceil(trace->length / board->pitch);
      int limit = MAX(distance * 7, CLAMP(visits / n, 90, 24000));
      int weight = board->refine ? 58 : 45;
      if (!pass || dragging) weight = 75;
      if (paths[i]) wire(board, start, paths[i], -1);
      // Each end can see a different nearby trunk. Alternate the search
      // direction, then compare both paths in the same direction.
      bool reverse = paths[i] && pass % 2;
      int src = reverse ? goal : start, dst = reverse ? start : goal;
      int at = connect_trace(board, trace, src, dst, dst, limit, weight);
      if (at < 0 && !paths[i]) at = connect_trace(board, trace, start, goal, goal, limit * 2, 24);
      if (at < 0 && !paths[i]) {
        // Even a short link may need the full search budget to escape a crowded pad.
        int budget = MAX(limit, MAX(1024, distance * 60));
        // Favor progress toward the goal while still pricing crowded lanes.
        at = connect_trace(board, trace, start, goal, goal, budget, 300);
      }
      if (at >= 0) {
        AUTO_FREE uint8_t* candidate = steps(board, dst, reverse);
        int cost = board->cells[goal].cost;
        if (reverse) cost = path_cost(board, start, candidate);
        if (!paths[i] || cost < path_cost(board, start, paths[i])) {
          free(paths[i]);
          paths[i] = candidate;
          candidate = NULL;
          ++improved;
        }
      }
      if (paths[i]) wire(board, start, paths[i], 1);
    }
    if (!improved && board->refine) break;
  }
  for (int i = n - 1; i >= 0; --i) {
    if (!paths[i]) continue;
    CodeTrace* trace = routes->traces + first + i;
    emit_path(board, routes, trace, paths[i], gates[trace->to]);
    free(paths[i]);
  }
}

// Moving a bundle by half a lane keeps through traces straight when its width changes by one.
enum { DRIFT = 48, CENTERS = 2 * DRIFT + 1 };

typedef struct {
  int line, low, high, sign;
  int before, after;
  const double* turns;
  CodePoint* point;
  int center;
  int8_t previous[CENTERS];
  unsigned run;
} Track;

// Refine each trace across all its forks. Swapping two continuing lanes
// is more disruptive than splitting a branch or crossing at a fork.
// Limit the quadratic search on very wide trunks, retaining every lane.
enum { LANE_LIMIT = 80, CROSS = 100, SPLIT = 3 * CROSS, SWAP = 13 * CROSS };

typedef struct {
  Track* group;
  int sign;
  uint8_t previous[LANE_LIMIT];
} Lane;

static int compare_tracks(const void* a, const void* b) {
  const Track *p = a, *q = b;
  if (p->line != q->line) return p->line - q->line;
  if (p->low != q->low) return p->low - q->low;
  return p->high - q->high;
}

static double lane_turn(const Track* t, int depth, bool after) {
  if (depth >= (after ? t->after : t->before)) return 0;
  int i = after ? depth + 1 : -depth;
  return t->sign * t->turns[i * t->sign];
}

// Compare the nearest forks first. If their lane orders conflict, keep
// the cramped end in order and put the crossover on the open approach.
static int compare_lanes(const void* a, const void* b, bool after) {
  const Track *p = a, *q = b;
  int i = 0, j = 0;
  int low = MAX(p->before, q->before), high = MAX(p->after, q->after);
  while (i < low || j < high) {
    // A crossing or an unrelated branch can subdivide a straight run.
    // Only advance to the other fork after an actual change of direction.
    while (after ? j < high : i < low) {
      int d = after ? j++ : i++;
      double x = lane_turn(p, d, after), y = lane_turn(q, d, after);
      if (x != y) return x < y ? -1 : 1;
      if (x) break;
    }
    after = !after;
  }
  if (p->sign != q->sign) return p->sign - q->sign;
  if (p->point == q->point) return 0;
  return p->point < q->point ? -p->sign : p->sign;
}

typedef int (*LaneCompare)(const void*, const void*);

static int compare_after(const void* a, const void* b) {
  return compare_lanes(a, b, true);
}

static int compare_before(const void* a, const void* b) {
  return compare_lanes(a, b, false);
}

static double approach(const Track* t, bool after) {
  int count = after ? t->after : t->before;
  if (!count) return 0;
  int step = after ? t->sign : -t->sign;
  CodePoint* p = t->point + (step > 0);
  return hypot(p[step].x - p->x, p[step].y - p->y);
}

static bool straight(const Track* t) {
  return t->before && fabs(*t->turns) < .001;
}

// Keep the same fork priority for the entire straight run. Changing
// priority midway through a bundle would weave the lanes back and forth.
static unsigned order_run(Track* tracks, unsigned used, CodePoint* points, Lane* lanes) {
  unsigned end = 0, widest = 0;
  Track* peak = tracks;
  while (end < used) {
    Track* group = tracks + end;
    if (end && (group->line != tracks->line || group->low != group[-1].high)) break;
    unsigned n = 1;
    while (end + n < used && !compare_tracks(group, group + n)) ++n;
    bool connected = !end;
    for (unsigned j = 0; !connected && j < n; ++j) connected = straight(group + j);
    if (!connected) break;
    if (n > widest) peak = group;
    if (n > widest) widest = n;
    for (unsigned j = 0; j < n; ++j) group[j].point->lanes = n;
    end += n;
  }
  double before = DBL_MAX, after = DBL_MAX;
  for (unsigned j = 0; j < widest; ++j) {
    double a = approach(peak + j, false), b = approach(peak + j, true);
    before = MIN(before, a);
    after = MIN(after, b);
  }
  LaneCompare compare = after < before ? compare_after : compare_before;
  for (unsigned i = 0; i < end;) {
    Track* group = tracks + i;
    unsigned n = group->point->lanes;
    if (n > 1) stable_sort(group, n, sizeof(Track), compare);
    for (unsigned j = 0; j < n; ++j) {
      Lane* lane = lanes + (group[j].point - points);
      lane->group = group;
      lane->sign = group[j].sign;
      group[j].point->offset = group[j].sign * (j - .5 * (n - 1));
    }
    i += n;
  }
  return end;
}

static double bend(CodePoint* p) {
  double x = p->x - p[-1].x, y = p->y - p[-1].y;
  double dx = p[1].x - p->x, dy = p[1].y - p->y;
  return atan2(x * dy - y * dx, x * dx + y * dy);
}

// Sort adjacent pieces of the same straight run together, including
// diagonals. The row-major cell order fixes the direction of the normal.
static int track_line(int width, int a, int b) {
  int x = a % width, y = a / width;
  if (y == b / width) return 4 * y + 3;
  int dx = (b % width > x) - (b % width < x);
  return 4 * (x - dx * y) + dx + 1;
}

// Remove the moving trace from the ranking. A fork tells us which side
// to take. For lanes that continue together, remember the previous rank.
static void lane_costs(Lane* lane, CodePoint* p, const double* turns, int i, int last,
  const int* previous, int* current, int split) {
  int count = p->lanes, width = i ? p[-1].lanes : 1;
  double center = .5 * (count - 1);
  double fork[2][LANE_LIMIT + 1] = {0};
  int joined[LANE_LIMIT] = {0}, change[LANE_LIMIT] = {0};
  // Give a lone branch the outside lane on its own side. Where two
  // exits disagree, charge for each through lane the branch must cross.
  int base = 0;
  bool lone_in = i && p[-1].lanes == 1;
  bool lone_out = i < last && p[1].lanes == 1;
  for (int j = 0; j < count; ++j) {
    Track* peer = lane->group + j;
    if (peer->point == p) continue;
    int sign = peer->sign * lane->sign;
    double pos = sign * peer->point->offset;
    int rank = pos + center - (pos > p->offset);
    for (int step = -1; step <= 1; step += 2) {
      if (step < 0 && !i) continue;
      if (step > 0 && i == last) continue;
      bool after = step * lane->sign > 0;
      if (!(after ? peer->after : peer->before)) continue;
      double delta = turns[i + (step > 0)] - lane->sign * lane_turn(peer, 0, after);
      if (fabs(delta) > .001) {
        fork[step > 0][rank + 1] = delta;
        bool lone = step < 0 ? lone_in : lone_out;
        int price = lone ? 2 * CROSS : CROSS;
        // A shallow crossover runs alongside the other branch. Give
        // these and busy forks first choice of the outside lanes.
        if (fabs(delta) < M_PI_2 - .001) price += CROSS;
        int branch = p[step].lanes, neighbor = peer->point[step * sign].lanes;
        price += (CROSS / 10) * MIN(count, MIN(branch, neighbor));
        if (delta > 0) base += price;
        change[rank] += delta > 0 ? -price : price;
      } else if (step < 0 && peer->point[-sign].lanes == ( unsigned )width) {
        double before = sign * peer->point[-sign].offset;
        joined[rank] = 1 + before + .5 * (width - 1) - (before > p[-1].offset);
      }
    }
  }
  // Prefer joining a matching branch to splitting a ribbon in two.
  int penalty[LANE_LIMIT] = {0};
  for (int j = 0; j < count; ++j) {
    for (int k = 0; k < 2; ++k) {
      double a = fork[k][j], b = fork[k][j + 1];
      if (!j || j == count - 1) {
        if (a || b) penalty[j] += split;
      } else if (a && b) {
        penalty[j] += split;
        if (fabs(a - b) < .001) penalty[j] += split;
      }
    }
    // Keep the existing slot when two alternatives are equally good.
    if (j - center != p->offset) ++penalty[j];
    current[j] = INT_MAX;
  }
  // Sweep the insertion point across the bundle. Passing a neighbor
  // adds or removes exactly one crossing at the preceding junction.
  for (int k = 0; k < width; ++k) {
    int cost = previous[k] + base;
    for (int j = 0; j < count - 1; ++j) {
      if (joined[j] && k >= joined[j]) cost += SWAP;
    }
    for (int j = 0; j < count; ++j) {
      int candidate = cost + penalty[j];
      if (candidate < current[j]) lane->previous[j] = k;
      if (candidate < current[j]) current[j] = candidate;
      cost += change[j];
      if (joined[j]) cost += k >= joined[j] ? -SWAP : SWAP;
    }
  }
}

static void order_trace(CodePoint* points, int n, Lane* lanes, const double* turns, int split) {
  int cost[2][LANE_LIMIT] = {0};
  for (int i = 0; i < n; ++i) {
    lane_costs(lanes + i, points + i, turns, i, n - 1, cost[i % 2], cost[(i + 1) % 2], split);
  }
  int best = 0;
  for (unsigned j = 1; j < points[n - 1].lanes; ++j) {
    if (cost[n % 2][j] < cost[n % 2][best]) best = j;
  }
  // Backtrack once. Shift the intervening lanes by one slot, keeping
  // their relative order and the pitch of every bundle intact.
  for (int i = n - 1; i >= 0; --i) {
    CodePoint* p = points + i;
    double pos = best - .5 * (p->lanes - 1);
    Lane* lane = lanes + i;
    for (unsigned j = 0; j < p->lanes && p->offset != pos; ++j) {
      Track* peer = lane->group + j;
      int sign = peer->sign * lane->sign;
      double other = sign * peer->point->offset;
      if (other > p->offset && other <= pos) peer->point->offset -= sign;
      if (other < p->offset && other >= pos) peer->point->offset += sign;
    }
    p->offset = pos;
    best = lane->previous[best];
  }
}

// Do not slide a bundle through the side of a nearby pad after routing.
static void drift_cost(Board* board, Track* group, int64_t* penalty) {
  // The low two bits of track_line encode the four forward grid directions in reverse order.
  int axis = 3 - (group->line & 3);
  int step = board->step[axis], normal = axis == 0 ? board->width : -1;
  double pitch = board->pitch / (axis % 2 ? M_SQRT2 : 1);
  double space[2] = {DRIFT, DRIFT}, roads[2] = {DRIFT, DRIFT};
  int lanes = group->point->lanes;
  for (int i = group->low; i <= group->high; i += step) {
    Cell* cell = board->cells + i;
    if (i < group->high) {
      for (int k = 0; k < 2; ++k) {
        for (int j = 1; j <= board->reach[axis % 2]; ++j) {
          int at = i + (k ? j : -j) * normal;
          if (at < 0 || at >= board->width * board->height) break;
          Cell* peer = board->cells + at;
          if (!peer->users[axis]) continue;
          double gap = 2 * pitch * j / CODE_LANE_PITCH - lanes - peer->users[axis];
          roads[k] = MIN(roads[k], gap - (peer->parallel[axis] - DRIFT) * (k ? -1 : 1));
        }
      }
    }
    if (cell->slots && (i == group->low || i == group->high)) {
      // Split spare rim space with the bundle on each side. The outward
      // direction reverses at the far end of this run.
      int d = i == group->low ? axis : axis + 4;
      int side = i == group->low ? 1 : -1;
      for (int k = 0; k < 2; k++) {
        int adjacent = (d + 8 + (k ? side : -side)) % 8;
        int load = traffic(board, i, adjacent);
        if (!load) continue;
        int room = 2 * cell->slots - lanes - load;
        roads[k] = MIN(roads[k], room / 2.);
      }
    }
    for (int k = 0; k < 2; ++k) {
      int room = cell->room[axis + 4 * k];
      if (room) space[k] = MIN(space[k], room - lanes);
    }
    // A shifted road still has to meet the pad at each end.
    if (cell->pad) {
      space[0] = MIN(space[0], 8.);
      space[1] = MIN(space[1], 8.);
    }
  }
  for (int x = -DRIFT; x <= DRIFT; ++x) {
    double road = MIN(roads[1] - x, roads[0] + x);
    if (road < 0) penalty[DRIFT + x] = 100000 * road * road;
    double gap = MIN(space[1] - x, space[0] + x);
    if (gap < 0) penalty[DRIFT + x] += 10000000 * gap * gap;
  }
}

// Pick the centers of the entire road together. At each fork, score every
// possible shift once. Prefer leaving the through lanes exactly in place,
// then spreading large moves over neighboring junctions.
static void align_run(Board* board, Track* tracks, unsigned length) {
  int64_t cost[CENTERS] = {0};
  int limit = 0, best = 0;
  unsigned parity = tracks->point->lanes % 2;
  // Reserve enough lateral travel for one side of a wide fork to peel
  // off without recentering every lane that carries straight through.
  int reach = 16;
  for (unsigned i = 0; i < length; i += tracks[i].point->lanes) {
    reach = MAX(reach, ( int )tracks[i].point->lanes);
  }
  reach = MIN(DRIFT, reach + reach % 2);
  for (unsigned i = 0; i < length;) {
    Track* group = tracks + i;
    unsigned n = group->point->lanes;
    int64_t move[4 * DRIFT + 1] = {0}, turn[CENTERS] = {0};
    drift_cost(board, group, turn);
    int shift_cost = 8000 + 500 * MIN(20, n);
    for (unsigned j = 0; j < n; ++j) {
      Track* t = group + j;
      CodePoint* p = t->point;
      // Remove this run's last shift. The roads meeting it at a bend
      // retain their positions, so they guide the next choice of center.
      p->offset -= .5 * group->center * t->sign;
      for (int step = -1; step <= 1; step += 2) {
        double bend = lane_turn(t, 0, step > 0);
        if (!bend) continue;
        int offset = 2 * t->sign * (p->offset - p[step * t->sign].offset);
        for (int x = -reach; x <= reach; ++x) {
          int64_t gap = offset + x;
          turn[DRIFT + x] += gap * gap;
        }
      }
      if (!straight(t)) continue;
      int shift = 2 * t->sign * (p->offset - p[-t->sign].offset);
      for (int d = -reach - limit; d <= reach + limit; ++d) {
        int64_t gap = abs(shift + d);
        if (gap) move[2 * DRIFT + d] += shift_cost + gap * (160 + 90 * gap);
      }
    }
    int64_t current[CENTERS] = {0};
    // A branch changes the width of the road. Keep its through lanes
    // on the same lattice even when the new center is half a lane away.
    int phase = n % 2 != parity;
    // A reserved trunk must leave enough rim on both sides for its outer lanes.
    int bound = group->point->trunk ? phase : reach - phase;
    best = -bound;
    for (int x = -bound; x <= bound; x += 2) {
      int64_t score = INT64_MAX;
      for (int y = -limit; y <= limit; y += 2) {
        int64_t candidate = cost[DRIFT + y] + move[2 * DRIFT + x - y];
        if (candidate >= score) continue;
        score = candidate;
        group->previous[DRIFT + x] = y;
      }
      current[DRIFT + x] = score + (x * x + abs(x)) + turn[DRIFT + x];
      if (current[DRIFT + x] < current[DRIFT + best]) best = x;
    }
    memcpy(cost, current, sizeof(cost));
    limit = bound;
    i += n;
  }
  while (length) {
    unsigned n = tracks[length - 1].point->lanes;
    length -= n;
    Track* group = tracks + length;
    for (unsigned j = 0; j < n; ++j) group[j].point->offset += .5 * group[j].sign * best;
    int axis = 3 - (group->line & 3);
    for (int i = group->low; i < group->high; i += board->step[axis]) {
      board->cells[i].parallel[axis] = DRIFT + best;
    }
    group->center = best;
    best = group->previous[DRIFT + best];
  }
}

typedef struct {
  unsigned first, end;
  double x, y, dx, dy, length, offset;
  double start, finish;
} Run;

// Separate successive 45-degree bends with equal straight sections.
// A right angle takes two bends, a 135-degree turn takes three.
static double setback(double dot) {
  if (dot > .5) return 0;
  double gap = .25 * CODE_PITCH;
  return dot < -.5 ? gap * (2 + M_SQRT2) : gap;
}

// Support lines meet at the lane's own corner, displaced from the grid node.
static void join_runs(Run* a, Run* b) {
  double x = b->x - a->x - a->length * a->dx;
  double y = b->y - a->y - a->length * a->dy;
  double cross = a->dx * b->dy - a->dy * b->dx;
  double dot = a->dx * b->dx + a->dy * b->dy;
  a->finish = b->start = 0;
  if (fabs(cross) < .001) {
    double side = a->dx * y - a->dy * x;
    double gap = a->dx * x + a->dy * y;
    if (fabs(side) < .001) return;
    // Slide consecutive lane changes along the road so their diagonals stay parallel.
    double stagger = copysign(1., side) * (M_SQRT2 - 1) * .5 * (a->offset + b->offset);
    double room = CODE_TANGENT + .5 * (fabs(side) - gap);
    a->finish = MAX(0., room + stagger);
    b->start = MAX(0., room - stagger);
    return;
  }
  double u = (b->dx * y - b->dy * x) / cross;
  double v = (a->dy * x - a->dx * y) / cross;
  double cut = CODE_TANGENT + setback(dot);
  a->finish = MAX(0., u + cut);
  b->start = MAX(0., v + cut);
}

// Remove a stop when its two bends would reverse the trace. Keep the
// grid vertices for lane ordering, bridge heights and hit testing.
static void trim_runs(CodePoint* p, unsigned last, const double* turns) {
  AUTO_FREE Run* runs = ALLOC(Run, last);
  unsigned count = 0;
  for (unsigned i = 0; i < last;) {
    unsigned j = i + 1;
    while (j < last && fabs(turns[j]) < .001 && p[j].offset == p[i].offset) ++j;
    double dx = p[j].x - p[i].x, dy = p[j].y - p[i].y;
    double length = hypot(dx, dy);
    if (length > .001) {
      Run* r = runs + count++;
      *r = (Run){.first = i,
        .end = j,
        .length = length,
        .offset = p[i].offset,
        .dx = dx / length,
        .dy = dy / length};
      r->x = p[i].x - r->dy * r->offset;
      r->y = p[i].y + r->dx * r->offset;
      while (count > 1) {
        Run* a = runs + count - 2;
        join_runs(a, a + 1);
        if (count == 2 || a->start + a->finish <= a->length + .001) break;
        *a = a[1];
        --count;
      }
    }
    while (i < j) p[i++].start = -1;
  }
  // Share the remaining straight between its bends. Growing a corner
  // only changes the tangent points, never a lane's position or heading.
  for (unsigned k = 1; k < count; ++k) {
    Run *a = runs + k - 1, *b = runs + k;
    double dot = a->dx * b->dx + a->dy * b->dy;
    if (dot < .5) continue;
    double extra = CODE_SWEEP - CODE_TANGENT;
    if (dot > .99) {
      double side = a->dx * (b->y - a->y) - a->dy * (b->x - a->x);
      extra = MIN(extra, fabs(side) / M_SQRT2 - CODE_TANGENT);
    }
    double room = MIN(a->length - a->start - a->finish, b->length - b->start - b->finish);
    extra = MIN(extra, .5 * room);
    if (extra <= 0) continue;
    a->finish += extra;
    b->start += extra;
  }
  for (unsigned k = 0; k < count; ++k) {
    Run* r = runs + k;
    double length = r->length;
    double start = MIN(length, r->start);
    double finish = MIN(length - start, r->finish);
    for (unsigned i = r->first; i < r->end; ++i) {
      double size = hypot(p[i + 1].x - p[i].x, p[i + 1].y - p[i].y);
      if (start <= size + .001 && finish <= length + .001) {
        p[i].start = MAX(0., start);
        p[i].finish = MAX(0., finish + size - length);
      }
      length -= size;
      start -= size;
    }
  }
}

// Consecutive turns and crossings share a height until the lane is in
// the clear. Only a straight with room on both sides can carry a handoff.
typedef struct {
  unsigned* height;
  List* above;
  int mark;
  unsigned below;
} Deck;

enum { PAD_ARM = 8 };

typedef struct {
  int cell, a, b;
  float x, y;
  Deck* deck;
} Passage;

static int compare_passages(const void* a, const void* b) {
  const Passage *p = a, *q = b;
  if (p->cell != q->cell) return p->cell - q->cell;
  if (p->a != q->a) return p->a - q->a;
  return p->b - q->b;
}

static int arm(int width, int at, int other) {
  int line = track_line(width, MIN(at, other), MAX(at, other));
  return 3 - (line & 3) + (other < at ? 4 : 0);
}

static bool open_straight(CodePoint* p, CodeRoutes* routes, CodeTrace* trace) {
  if (p->start < 0) return false;
  double half = .5 * hypot(p[1].x - p->x, p[1].y - p->y);
  // Keep the entire pad connection on one bridge.
  double width = CODE_PITCH + CODE_RAMP + fabs(p->offset);
  if (half <= CODE_RAMP + CODE_LANE_PITCH) return false;
  if (half - MAX(p->start, p->finish) <= 2 * CODE_LANE_PITCH) return false;
  double x = .5 * (p->x + p[1].x), y = .5 * (p->y + p[1].y);
  CodePoint a = routes->pads[trace->to], b = routes->pads[trace->from];
  if (hypot(a.x - x, a.y - y) < routes->radii[trace->to] + width) return false;
  return hypot(b.x - x, b.y - y) > routes->radii[trace->from] + width;
}

// Cairo quantizes path coordinates to 24.8 before subdividing a cubic.
// Match those samples at tight clearances while retaining true arcs for display.
static Vertex fixed(double x, double y) {
  return (Vertex){nearbyint(x * 256) / 256, nearbyint(y * 256) / 256};
}

static Vertex middle(Vertex a, Vertex b) {
  double x = floor((a.x + b.x) * 128), y = floor((a.y + b.y) * 128);
  return (Vertex){x / 256, y / 256};
}

static void flatten(Array* path, Vertex a, Vertex b, Vertex c, Vertex d) {
  double dx = d.x - a.x, dy = d.y - a.y;
  double first = fabs(dx * (b.y - a.y) - dy * (b.x - a.x));
  double last = fabs(dx * (c.y - a.y) - dy * (c.x - a.x));
  if (MAX(first, last) <= .01 * hypot(dx, dy)) return append(path, d);
  Vertex ab = middle(a, b), bc = middle(b, c), cd = middle(c, d);
  Vertex left = middle(ab, bc), right = middle(bc, cd), mid = middle(left, right);
  flatten(path, a, ab, left, mid);
  flatten(path, mid, right, cd, d);
}

// The only curved part of a trace is a tangent one-eighth circle.
static void elbow(Array* cr, double x, double y, double dx, double dy, double side, double cut) {
  double r = cut / (M_SQRT2 - 1);
  double radius = side * r;
  double cx = x - cut * dx - radius * dy;
  double cy = y - cut * dy + radius * dx;
  double start = atan2(-side * dx, side * dy);
  double sweep = side * M_PI_4;
  if (!cr) return emit_arc(cx, cy, r, start, sweep);
  double end = start + sweep, h = 4. / 3 * r * tan(.25 * sweep);
  double ax = cx + r * cos(start), ay = cy + r * sin(start);
  double bx = cx + r * cos(end), by = cy + r * sin(end);
  Vertex a = fixed(ax, ay), b = fixed(ax - h * sin(start), ay + h * cos(start));
  Vertex c = fixed(bx + h * sin(end), by - h * cos(end)), d = fixed(bx, by);
  append(cr, a);
  flatten(cr, a, b, c, d);
}

static void turn(Array* cr, CodeLane a, double tx, double ty, double ux, double uy) {
  double dx = a.dx, dy = a.dy;
  double rx = tx - a.tx, ry = ty - a.ty;
  double cross = dx * uy - dy * ux, across = dx * ry - dy * rx;
  if (fabs(cross) > .001) {
    double side = copysign(1., cross);
    double dot = dx * ux + dy * uy;
    double d = (rx * uy - ry * ux) / cross - setback(dot);
    double x = a.tx + d * dx, y = a.ty + d * dy;
    double after = (tx - x) * ux + (ty - y) * uy;
    double cut = dot > .5 ? CLAMP(MIN(d, after), CODE_TANGENT, CODE_SWEEP) : CODE_TANGENT;
    elbow(cr, x, y, dx, dy, side, cut);
    int extra = (dot < .5) + (dot < -.5);
    for (int i = 0; i < extra; ++i) {
      double vx = (dx - side * dy) / M_SQRT2;
      dy = (dy + side * dx) / M_SQRT2;
      dx = vx;
      x += .25 * CODE_PITCH * M_SQRT2 * dx;
      y += .25 * CODE_PITCH * M_SQRT2 * dy;
      elbow(cr, x, y, dx, dy, side, CODE_TANGENT);
    }
  } else if (fabs(across) > .001) {
    // Change lanes with a straight diagonal between opposite turns.
    double side = copysign(1., across);
    double vx = (dx - side * dy) / M_SQRT2, vy = (dy + side * dx) / M_SQRT2;
    double cut = .5 * (dx * rx + dy * ry - fabs(across));
    // After skipping a short run the offset can be less than a lane.
    // Limit both arcs to the diagonal so they never double back.
    double tangent = MIN(CLAMP(cut, CODE_TANGENT, CODE_SWEEP), fabs(across) / M_SQRT2);
    elbow(cr, a.tx + cut * dx, a.ty + cut * dy, dx, dy, side, tangent);
    elbow(cr, tx - cut * dx, ty - cut * dy, vx, vy, -side, tangent);
  }
  Vertex point = fixed(tx, ty);
  if (cr) append(cr, point);
}

bool code_nodes_lane(Array* cr, CodeLane* lane, CodePoint p, CodePoint q) {
  if (p.start < 0) return false;
  double dx = q.x - p.x, dy = q.y - p.y, length = hypot(dx, dy);
  if (length < .01) return false;
  dx /= length;
  dy /= length;
  double x = p.x - dy * p.offset + dx * p.start, y = p.y + dx * p.offset + dy * p.start;
  if (!lane->length) {
    Vertex point = fixed(x, y);
    if (cr) append(cr, point);
  } else if (fabs(lane->tx - x) + fabs(lane->ty - y) > .001) {
    turn(cr, *lane, x, y, dx, dy);
  }
  double tx = q.x - dy * p.offset - dx * p.finish, ty = q.y + dx * p.offset - dy * p.finish;
  *lane = (CodeLane){x, y, tx, ty, dx, dy, length};
  return true;
}

// A diagonal can cross between grid points. Index potential transitions
// by cell, then test their clearance against the actual rounded paths.
typedef struct {
  double x, y, dx, dy;
  int owner, next;
  bool clear;
} Ramp;

// Separating axes for a line segment and the oriented rectangle around
// the transition. Allow one adjacent lane at exactly the nominal pitch.
static bool crosses_ramp(Ramp* r, double x, double y, double dx, double dy) {
  double rx = x - r->x, ry = y - r->y;
  double u = rx * r->dx + ry * r->dy, v = rx * r->dy - ry * r->dx;
  double du = dx * r->dx + dy * r->dy, dv = dx * r->dy - dy * r->dx;
  double gap = CODE_LANE_PITCH - .04, reach = CODE_RAMP + gap;
  if (fabs(2 * v + dv) > 2 * gap + fabs(dv)) return false;
  if (fabs(2 * u + du) > 2 * reach + fabs(du)) return false;
  return fabs(dx * ry - dy * rx) <= reach * fabs(dv) + gap * fabs(du);
}

static void check_clearance(Board* board, CodeRoutes* routes, Ramp* ramps, int owner, Array* path) {
  CodeTrace* trace = routes->traces + owner;
  // Walk the grid in half-cell steps. Test each candidate against the full segment.
  Vertex* points = path->data;
  for (unsigned i = 1; i < path->len; ++i) {
    double x = points[i - 1].x, y = points[i - 1].y;
    double dx = points[i].x - x, dy = points[i].y - y;
    double length = hypot(dx, dy);
    if (!length) continue;
    int steps = ceil(2 * length / board->pitch);
    for (int k = 0; k < steps; ++k) {
      double f = (k + .5) / steps;
      int at = pad_cell(board, (CodePoint){.x = x + f * dx, .y = y + f * dy});
      for (int j = -1; j < 8; ++j) {
        int cell = at + (j < 0 ? 0 : board->step[j]);
        if (cell < 0 || cell >= board->width * board->height) continue;
        // Check the finished lane after shifts and corner trimming.
        int pad = board->cells[cell].pad - 1;
        bool obstacle = pad >= 0 && pad != trace->from && pad != trace->to;
        if (obstacle && !trace->blocked) {
          double u = routes->pads[pad].x - x, v = routes->pads[pad].y - y;
          double t = CLAMP((u * dx + v * dy) / (length * length), 0., 1.);
          double room = routes->radii[pad] - 3 * CODE_LANE_PITCH;
          if (hypot(u - t * dx, v - t * dy) < room) trace->blocked = true;
        }
        for (int index = board->heap[cell]; index >= 0; index = ramps[index].next) {
          Ramp* r = ramps + index;
          if (!r->clear || r->owner == owner) continue;
          if (crosses_ramp(r, x, y, dx, dy)) r->clear = false;
        }
      }
    }
  }
}

static Ramp* find_ramps(Board* board, CodeRoutes* routes) {
  Ramp* ramps = ZERO(Ramp, routes->points->len);
  // The route search is finished. Reuse its heap as heads of per-cell lists.
  memset(board->heap, -1, sizeof(int) * board->width * board->height);
  for (int i = 0; i < routes->links; ++i) {
    CodeTrace* t = routes->traces + i;
    for (unsigned j = 1; j + 2 < t->count; ++j) {
      unsigned index = t->start + j;
      CodePoint* p = &at_index(routes->points, CodePoint, index);
      if (!open_straight(p, routes, t)) continue;
      double dx = p[1].x - p->x, dy = p[1].y - p->y, length = hypot(dx, dy);
      dx /= length;
      dy /= length;
      double x = p->x + dx * .5 * length - dy * p->offset;
      double y = p->y + dy * .5 * length + dx * p->offset;
      int cell = pad_cell(board, (CodePoint){.x = x, .y = y});
      if (cell < 0 || cell >= board->width * board->height) continue;
      ramps[index] = (Ramp){x, y, dx, dy, i, board->heap[cell], true};
      board->heap[cell] = index;
    }
  }
  AUTO_ARRAY cr = array_new(sizeof(Vertex), 0);
  for (int i = 0; i < routes->links; ++i) {
    CodeTrace* t = routes->traces + i;
    CodeLane lane = {0};
    for (unsigned j = 0; j + 1 < t->count; ++j) {
      CodePoint* p = &at_index(routes->points, CodePoint, t->start + j);
      if (!code_nodes_lane(cr, &lane, p[0], p[1])) continue;
      Vertex end = fixed(lane.tx, lane.ty);
      append(cr, end);
    }
    check_clearance(board, routes, ramps, i, cr);
    cr->len = 0;
  }
  return ramps;
}

// A branch and the road it cuts across get one above/below decision,
// even when only some of their lanes actually intersect.
typedef struct {
  Passage* paths;
  unsigned count;
} Road;

typedef struct {
  Road lower, upper;
  uint64_t weight, priority;
  unsigned retries, pending;
  int visit;
} Crossing;

static int compare_offsets(const void* a, const void* b) {
  int order = compare_passages(a, b);
  if (order) return order;
  const Passage *p = a, *q = b;
  return (p->x > q->x) - (p->x < q->x);
}

static int shared_arm(Passage* p, Passage* q) {
  if (p->a == q->a || p->a == q->b) return p->a;
  if (p->b == q->a || p->b == q->b) return p->b;
  return -1;
}

// Look outward along the shared arm. Two lanes cross if their order
// along that arm disagrees with the angular order of their exits.
static uint64_t fork_overlap(Road* a, Road* b, int arm) {
  Passage *p = a->paths, *q = b->paths;
  int u = (p->a + p->b - 2 * arm + 8) % 8;
  int v = (q->a + q->b - 2 * arm + 8) % 8;
  unsigned first = a->count, last = 0, begin = b->count, end = 0;
  uint64_t weight = 0;
  for (unsigned i = 0; i < a->count; ++i) {
    float x = arm == p->a ? p[i].x : p[i].y;
    for (unsigned j = 0; j < b->count; ++j) {
      float y = arm == q->a ? q[j].x : q[j].y;
      if ((x - y) * (u - v) <= 0) continue;
      first = MIN(first, i);
      last = i + 1;
      begin = MIN(begin, j);
      end = MAX(end, j + 1);
      ++weight;
    }
  }
  if (!weight) return 0;
  *a = (Road){p + first, last - first};
  *b = (Road){q + begin, end - begin};
  return weight;
}

static void crossing(Array* list, Road a, Road b) {
  Passage *p = a.paths, *q = b.paths;
  bool straight = p->b != PAD_ARM && p->b - p->a == 4;
  bool wider = a.count > b.count || (a.count == b.count && straight);
  Crossing full = {0};
  full.lower = wider ? b : a;
  full.upper = wider ? a : b;
  if (q->a == PAD_ARM && p->b == PAD_ARM) {
    Crossing edge = {.lower = a, .upper = b, .weight = a.count * b.count};
    edge.priority = edge.weight + b.count;
    return append(list, edge);
  }
  if (p->b == PAD_ARM || q->b == PAD_ARM) {
    // At a pad, adjacent approaches can touch as they fan into the node.
    // Keep each approach together unless another crossing takes precedence.
    if (p->b != q->b || a.count + b.count <= 2) return;
    if (q->a - p->a != 1 && q->a - p->a != 7) return;
    return append(list, full);
  }
  int arm = shared_arm(p, q);
  if (arm < 0 && p->b >= q->b) return;
  uint64_t weight = ( uint64_t )a.count * b.count;
  if (arm >= 0) {
    weight = fork_overlap(&a, &b, arm);
    if (!weight) return;
    // Rounding can bring extra lanes into the same crossing. Extend
    // the order to them after the required crossings are settled.
    if (a.count + b.count < full.lower.count + full.upper.count) append(list, full);
  }
  Crossing c = {.weight = weight};
  c.lower = wider ? b : a;
  c.upper = wider ? a : b;
  // Give wide roads earlier choice between junctions. Within one
  // junction, settle the largest actual overlap first.
  c.priority = weight + full.upper.count;
  append(list, c);
}

static int compare_crossings(const void* a, const void* b) {
  const Crossing *p = a, *q = b;
  if (p->retries != q->retries) return p->retries > q->retries ? -1 : 1;
  if (p->priority != q->priority) return p->priority > q->priority ? -1 : 1;
  int cell = p->lower.paths->cell - q->lower.paths->cell;
  if (cell) return cell;
  if (p->weight != q->weight) return p->weight > q->weight ? -1 : 1;
  int cmp = compare_passages(p->lower.paths, q->lower.paths);
  return cmp ? cmp : compare_passages(p->upper.paths, q->upper.paths);
}

// A span between safe ramps has one height. Follow previously chosen
// bridges upward to check whether a proposed order would create a cycle.
static bool reaches(Deck** queue, Road a, Road b, int visit) {
  unsigned count = 0;
  for (unsigned i = 0; i < b.count; ++i) b.paths[i].deck->mark = -visit;
  for (unsigned i = 0; i < a.count; ++i) {
    Deck* d = a.paths[i].deck;
    if (d->mark == -visit) return true;
    if (d->mark == visit) continue;
    d->mark = visit;
    queue[count++] = d;
  }
  for (unsigned i = 0; i < count; ++i) {
    for (List* link = queue[i]->above; link; link = link->next) {
      Crossing* c = link->data;
      if (c->visit == visit) continue;
      c->visit = visit;
      for (unsigned j = 0; j < c->upper.count; ++j) {
        Deck* d = c->upper.paths[j].deck;
        if (d->mark == -visit) return true;
        if (d->mark == visit) continue;
        d->mark = visit;
        queue[count++] = d;
      }
    }
  }
  return false;
}

// Branches sharing an approach should pass a third road on the same
// level, including when that road itself turns out of the bundle.
static bool neighbors(Road a, Road b, Road other, Road across) {
  if (compare_passages(b.paths, across.paths)) return false;
  Passage *p = a.paths, *q = other.paths, *r = b.paths;
  int arm = shared_arm(p, q);
  if (arm < 0) return false;
  if (arm != r->a && arm != r->b) return true;
  int u = (p->a + p->b - 2 * arm + 8) % 8;
  int v = (q->a + q->b - 2 * arm + 8) % 8;
  int w = (r->a + r->b - 2 * arm + 8) % 8;
  return (u < w) == (v < w);
}

static bool follows(Crossing* a, Road lower, Road upper) {
  if (neighbors(a->lower, a->upper, lower, upper)) return true;
  return neighbors(a->upper, a->lower, upper, lower);
}

static bool order_site(Deck** queue, Crossing* site, unsigned n, int* visit) {
  unsigned priority = 0;
  for (unsigned i = 0; i < n; ++i) {
    Crossing* c = site + i;
    c->pending = 0;
    bool match = false, flip = false;
    for (unsigned j = 0; j < i && !match; ++j) {
      if (!site[j].pending) continue;
      flip = follows(site + j, c->upper, c->lower);
      match = flip || follows(site + j, c->lower, c->upper);
    }
    Road low = flip ? c->upper : c->lower, high = flip ? c->lower : c->upper;
    if (reaches(queue, high, low, ++(*visit))) {
      bool conflict = reaches(queue, low, high, ++(*visit));
      // A split within one crossing takes precedence over matching a neighbor.
      if (conflict || match) priority += conflict ? LANE_LIMIT : 1;
      if (conflict) continue;
      flip = !flip;
    }
    if (flip) {
      Road temp = c->upper;
      c->upper = c->lower;
      c->lower = temp;
    }
    c->pending = c->lower.count;
    for (unsigned j = 0; j < c->lower.count; ++j) {
      Deck* d = c->lower.paths[j].deck;
      d->above = prepend(d->above, c);
    }
    for (unsigned j = 0; j < c->upper.count; ++j) ++c->upper.paths[j].deck->below;
  }
  if (!priority || !site->weight) return false;
  for (unsigned i = 0; i < n; ++i) site[i].retries += priority;
  return true;
}

static void stack_roads(Array* list, Deck* decks, unsigned count) {
  AUTO_FREE Deck** queue = ALLOC(Deck*, count);
  Crossing* all = ( Crossing* )list->data;
  // Decide busy junctions first. When a cycle forces a split, give
  // that junction first choice on the next bounded pass.
  int visit = 0;
  for (int remaining = 8; remaining; --remaining) {
    sort_array(list, compare_crossings);
    bool retry = false;
    for (unsigned i = 0; i < list->len;) {
      unsigned j = i + 1;
      int cell = all[i].lower.paths->cell;
      while (j < list->len && all[j].lower.paths->cell == cell) {
        if (all[j].priority != all[i].priority) break;
        ++j;
      }
      retry |= order_site(queue, all + i, j - i, &visit);
      i = j;
    }
    if (!retry || remaining == 1) break;
    for (unsigned i = 0; i < count; ++i) {
      free_list(decks[i].above);
      decks[i].above = NULL;
      decks[i].below = 0;
    }
  }
  // Release a bridge only when every lower lane has its final height.
  unsigned n = 0;
  for (unsigned i = 0; i < count; ++i) {
    if (!decks[i].below) queue[n++] = decks + i;
  }
  for (unsigned i = 0; i < n; ++i) {
    for (List* link = queue[i]->above; link; link = link->next) {
      Crossing* c = link->data;
      if (--c->pending) continue;
      unsigned high = 0;
      for (unsigned j = 0; j < c->lower.count; ++j) {
        high = MAX(high, *c->lower.paths[j].deck->height);
      }
      for (unsigned j = 0; j < c->upper.count; ++j) {
        Deck* d = c->upper.paths[j].deck;
        *d->height = MAX(*d->height, high + 1);
        if (!--d->below) queue[n++] = d;
      }
    }
    free_list(queue[i]->above);
  }
}

// Opposite diagonals meet in the middle of a grid square. Give the
// crossing a separate key even though neither route turns here.
static void diagonals(
  Board* board, Array* paths, int at, int end, int dir, float offset, Deck* a, Deck* b) {
  int step = board->step[dir], lane = dir % 4, other = lane ^ 2;
  int length = (end - at) / step;
  for (int i = 0; i < length; ++i, at += step) {
    int cell = MIN(at, at + step) - (lane == 3);
    int base = cell + (lane == 1);
    bool sparse = board->cells[cell].diagonals & (1 << other);
    if (!sparse && !board->cells[base].users[other]) continue;
    float side = dir == lane ? offset : -offset;
    Passage p = {-cell - 1, lane, lane + 4, side, -side, 2 * i + 1 < length ? a : b};
    append(paths, p);
  }
}

// A bend can sweep across several pad exits without touching the
// center cell. Give the passing lanes one height decision at the rim.
static void pad_crossings(Board* board, CodeTrace* t, Array* paths, int at, int end, int dir,
  unsigned width, Deck* a, Deck* b) {
  int step = board->step[dir], count = (end - at) / step;
  int previous = 0;
  for (int i = 0; i <= count; ++i, at += step) {
    Cell* cell = board->cells + at;
    int center = cell->nearby;
    if (center <= 0 || center == previous || cell->capacity > 7 + width) continue;
    int pad = board->cells[center].pad;
    if (pad == t->from + 1 || pad == t->to + 1) continue;
    Passage road = {center, PAD_ARM, PAD_ARM, 0, 0, 2 * i < count ? a : b};
    append(paths, road);
    previous = center;
  }
}

static int compare_shadows(const void* a, const void* b) {
  const CodeShadow *p = a, *q = b;
  return (p->height > q->height) - (p->height < q->height);
}

// Map the two road normals to a soft footprint under the upper bundle.
// A single shadow per junction avoids stacking shade for every pair of lanes.
static void bridge_shadows(Board* board, Array* list, Array* shadows) {
  int last = INT_MAX;
  for (unsigned i = 0; i < list->len; ++i) {
    Crossing c = at_index(list, Crossing, i);
    Passage *a = c.upper.paths, *b = c.lower.paths;
    int cell = a->cell;
    if (!c.weight || last == cell) continue;
    if (a->b == PAD_ARM || b->b == PAD_ARM) continue;
    if (shared_arm(a, b) >= 0) continue;
    unsigned height = UINT_MAX, below = 0;
    for (unsigned j = 0; j < c.upper.count; ++j) height = MIN(height, *a[j].deck->height);
    for (unsigned j = 0; j < c.lower.count; ++j) below = MAX(below, *b[j].deck->height);
    if (height <= below) continue;
    CodePoint p = point(board, cell < 0 ? -cell - 1 : cell);
    if (cell < 0) p.x += .5 * board->pitch;
    if (cell < 0) p.y += .5 * board->pitch;
    double u = (a->a + a->b - 4) * M_PI / 8;
    double v = (b->a + b->b - 4) * M_PI / 8;
    double x = .5 * (a->x + a[c.upper.count - 1].x);
    double y = .5 * (b->x + b[c.lower.count - 1].x);
    double w = (5 + .55 * c.upper.count) * CODE_LANE_PITCH;
    double h = (5 + c.lower.count) * CODE_LANE_PITCH;
    Matrix m = {-sin(u) / w, -sin(v) / h, cos(u) / w, cos(v) / h, -x / w, -y / h};
    if (fabs(sin(u - v)) < .5 || !invert(&m)) continue;
    m.x0 += p.x;
    m.y0 += p.y;
    CodeShadow shadow = {m, height};
    append(shadows, shadow);
    last = cell;
  }
  sort_array(shadows, compare_shadows);
}

static void assign_bridges(Board* board, CodeRoutes* routes) {
  AUTO_FREE Ramp* ramps = find_ramps(board, routes);
  AUTO_FREE Deck* decks = ZERO(Deck, routes->points->len);
  AUTO_ARRAY paths = array_new(sizeof(Passage), 0);
  unsigned count = 0;
  for (int i = 0; i < routes->links; ++i) {
    CodeTrace* t = routes->traces + i;
    if (t->count < 2) continue;
    CodePoint* p = &at_index(routes->points, CodePoint, t->start);
    Deck* deck = decks + count++;
    deck->height = &p->height;
    *deck->height = 1;
    int at = pad_cell(board, p[0]), prev = at;
    for (unsigned j = 0; j + 1 < t->count; ++j) {
      int next = pad_cell(board, p[j + 1]);
      int b = arm(board->width, at, next);
      if (j) {
        int a = arm(board->width, at, prev);
        float x = -p[j - 1].offset, y = p[j].offset;
        Passage path = {.cell = at, .a = MIN(a, b), .b = MAX(a, b), .deck = deck};
        path.x = a < b ? x : y;
        path.y = a < b ? y : x;
        append(paths, path);
        if (abs(a - b) == 4) *deck->height = MAX(*deck->height, 2u);
      } else {
        Passage tip = {at, b, PAD_ARM, p[j].offset, 0, deck};
        append(paths, tip);
      }
      Deck* before = deck;
      if (ramps[t->start + j].clear) {
        deck = decks + count++;
        deck->height = &p[j].height;
        *deck->height = 1;
      }
      pad_crossings(board, t, paths, at, next, b, p[j].lanes, before, deck);
      if (b % 2) diagonals(board, paths, at, next, b, p[j].offset, before, deck);
      if (j + 2 == t->count) {
        Passage tip = {next, b ^ 4, PAD_ARM, -p[j].offset, 0, deck};
        append(paths, tip);
      }
      prev = at;
      at = next;
    }
  }
  if (!paths->len) return;
  sort_array(paths, compare_offsets);
  Passage* p = ( Passage* )paths->data;
  AUTO_ARRAY list = array_new(sizeof(Crossing), 0);
  for (unsigned i = 0; i < paths->len;) {
    unsigned n = 1;
    while (i + n < paths->len && !compare_passages(p + i, p + i + n)) ++n;
    for (unsigned j = i + n; j < paths->len && p[j].cell == p[i].cell && p[j].a <= p[i].b;) {
      unsigned m = 1;
      while (j + m < paths->len && !compare_passages(p + j, p + j + m)) ++m;
      crossing(list, (Road){p + i, n}, (Road){p + j, m});
      j += m;
    }
    i += n;
  }
  Crossing* all = ( Crossing* )list->data;
  for (unsigned i = 0; i < list->len;) {
    unsigned j = i;
    uint64_t priority = 0;
    while (j < list->len && all[i].lower.paths->cell == all[j].lower.paths->cell) {
      priority = MAX(priority, all[j].priority);
      ++j;
    }
    for (; i < j; ++i) all[i].priority = all[i].weight ? priority : 0;
  }
  stack_roads(list, decks, count);
  bridge_shadows(board, list, routes->shadows);
}

// Trees and highways are routed separately. Split both at every common
// junction so even a partial overlap gets distinct, consistently ordered lanes.
static void split_runs(Board* board, CodeRoutes* routes) {
  AUTO_ARRAY raw = routes->points;
  routes->points = array_new(sizeof(CodePoint), raw->len);
  for (int i = 0; i < routes->links; ++i) {
    CodeTrace* trace = routes->traces + i;
    if (!trace->count) continue;
    CodePoint* p = &at_index(raw, CodePoint, trace->start);
    trace->start = routes->points->len;
    int at = pad_cell(board, p[0]);
    append(routes->points, p[0]);
    for (unsigned j = 1; j < trace->count; ++j) {
      int end = pad_cell(board, p[j]);
      int step = board->step[arm(board->width, at, end)];
      while (at != end) {
        at += step;
        Cell* cell = board->cells + at;
        if (!cell->split && __builtin_popcount(cell->exits) <= 2) continue;
        CodePoint q = point(board, at);
        append(routes->points, q);
      }
    }
    trace->count = routes->points->len - trace->start;
    if (trace->count < 2) trace->count = 0;
    if (!trace->count) continue;
    CodePoint* run = &at_index(routes->points, CodePoint, trace->start);
    if (routes->pads[trace->to].trunk) run[0].trunk = true;
    if (routes->pads[trace->from].trunk) run[trace->count - 2].trunk = true;
  }
}

static void assign_tracks(Board* board, CodeRoutes* routes) {
  CodeTrace* traces = routes->traces;
  int count = routes->links;
  if (!routes->points->len) return;
  split_runs(board, routes);
  AUTO_FREE Track* tracks = ALLOC(Track, routes->points->len);
  AUTO_FREE double* turns = ALLOC(double, routes->points->len);
  unsigned used = 0;
  for (int i = 0; i < count; ++i) {
    CodeTrace* trace = traces + i;
    if (trace->count < 2) continue;
    CodePoint* p = &at_index(routes->points, CodePoint, trace->start);
    int a = pad_cell(board, p[0]);
    double* angles = turns + trace->start;
    int last = trace->count - 2;
    for (int j = 0; j <= last; ++j) {
      int b = pad_cell(board, p[j + 1]);
      if (j) angles[j] = bend(p + j);
      // Compare both travel directions starting at the lower cell index.
      int before = a < b ? j : last - j;
      const double* first = angles + j + (a >= b);
      int line = track_line(board->width, MIN(a, b), MAX(a, b));
      tracks[used++] = (Track){
        line, MIN(a, b), MAX(a, b), a < b ? 1 : -1, before, last - before, first, p + j, 0, {0}, 0};
      a = b;
    }
  }
  stable_sort(tracks, used, sizeof(Track), compare_tracks);
  CodePoint* points = ( CodePoint* )routes->points->data;
  AUTO_FREE Lane* lanes = ALLOC(Lane, routes->points->len);
  for (unsigned i = 0; i < used;) {
    tracks[i].run = order_run(tracks + i, used - i, points, lanes);
    i += tracks[i].run;
  }
  for (int i = 0; i < count; ++i) {
    CodeTrace* t = traces + i;
    for (unsigned j = 0; j + 1 < t->count; ++j) {
      t->widest = MAX(t->widest, points[t->start + j].lanes);
    }
  }
  // First let traces change groups to untangle forks. Once both
  // directions have settled, favor keeping each branch together.
  for (int pass = 0; pass < 6; ++pass) {
    int split = pass < 2 ? CROSS : SPLIT;
    for (int j = 0; j < count; ++j) {
      int i = pass % 2 ? count - 1 - j : j;
      CodeTrace* t = traces + i;
      if (t->widest < 2 || t->widest > LANE_LIMIT) continue;
      order_trace(points + t->start, t->count - 1, lanes + t->start, turns + t->start, split);
    }
  }
  for (int i = 0; i < board->width * board->height; ++i) {
    memset(board->cells[i].parallel, DRIFT, 4);
  }
  // Let neighboring runs agree on their offsets across turns.
  for (int pass = 0; pass < 3; ++pass) {
    for (unsigned i = 0; i < used;) {
      unsigned n = tracks[i].run;
      align_run(board, tracks + i, n);
      i += n;
    }
  }
  for (int i = 0; i < count; ++i) {
    CodeTrace* trace = traces + i;
    if (trace->count < 2) continue;
    CodePoint* p = &at_index(routes->points, CodePoint, trace->start);
    // Convert lane ranks to map units before trimming the bends.
    for (unsigned j = 0; j + 1 < trace->count; ++j) p[j].offset *= CODE_LANE_PITCH;
    trim_runs(p, trace->count - 1, turns + trace->start);
  }
  assign_bridges(board, routes);
}

// A channel that cannot carry a bundle may still fit a single lane.
// Search only around the blocked link, on a finer grid with a hard pad
// boundary. Keep each corner small enough for two bends in one step.
static void detour(Board* board, CodeRoutes* routes, CodeTrace* trace) {
  CodePoint a = routes->pads[trace->to], b = routes->pads[trace->from];
  double pitch = CODE_PITCH / 4;
  double span = fabs(a.x - b.x) + 16 * CODE_PITCH;
  double rise = fabs(a.y - b.y) + 16 * CODE_PITCH;
  pitch = MAX(pitch, sqrt(span * rise / 180000.));
  Board local = *board;
  local.refine = local.fine = true;
  local.pitch = pitch;
  local.left = MIN(a.x, b.x) - 8 * CODE_PITCH;
  local.top = MIN(a.y, b.y) - 8 * CODE_PITCH;
  local.width = ceil(span / pitch) + 1;
  local.height = ceil(rise / pitch) + 1;
  int cells = local.width * local.height;
  AUTO_FREE Cell* grid = ZERO(Cell, cells);
  AUTO_FREE int* heap = ALLOC(int, cells + 1);
  local.cells = grid;
  local.heap = heap;
  for (int d = 0; d < 8; ++d) local.step[d] = local.dx[d] + local.width * local.dy[d];
  for (int i = 0; i < routes->count; ++i) {
    if (i == trace->from || i == trace->to) continue;
    CodePoint p = routes->pads[i];
    // A diagonal can pass closer to the center than either endpoint.
    double r = hypot(routes->radii[i] - 3 * CODE_LANE_PITCH, pitch / M_SQRT2);
    int x0 = MAX(0, floor((p.x - r - local.left) / pitch));
    int x1 = MIN(local.width - 1, ceil((p.x + r - local.left) / pitch));
    int y0 = MAX(0, floor((p.y - r - local.top) / pitch));
    int y1 = MIN(local.height - 1, ceil((p.y + r - local.top) / pitch));
    for (int y = y0; y <= y1; ++y) {
      for (int x = x0; x <= x1; ++x) {
        int at = x + y * local.width;
        CodePoint q = point(&local, at);
        if (hypot(q.x - p.x, q.y - p.y) < r) grid[at].pad = -1;
      }
    }
  }
  CodeTrace single = *trace;
  single.load = 0;
  int start = pad_cell(&local, a), goal = pad_cell(&local, b);
  if (start == goal || connect_trace(&local, &single, start, goal, goal, cells, 10) < 0) {
    trace->count = 0;
    routes->incomplete = true;
    return;
  }
  AUTO_FREE uint8_t* path = steps(&local, goal, false);
  emit_path(&local, routes, trace, path, start);
  trace->blocked = false;
  CodePoint* p = &at_index(routes->points, CodePoint, trace->start);
  for (unsigned i = 0; i + 1 < trace->count; ++i) {
    p[i].lanes = p[i].height = 1;
    double length = hypot(p[i + 1].x - p[i].x, p[i + 1].y - p[i].y);
    double cut = MIN(.5 * length, CODE_SWEEP);
    if (i) p[i].start = cut;
    if (i + 2 < trace->count) p[i].finish = cut;
  }
}

void code_nodes_route(CodeRoutes* routes, bool dragging) {
  if (!routes->links) return;
  Board board = {.dx = {1, 1, 0, -1, -1, -1, 0, 1}, .dy = {0, 1, 1, 1, 0, -1, -1, -1}};
  prepare(&board, routes);
  AUTO_FREE int* gates = trunk_gates(&board, routes);
  stable_sort(routes->traces, routes->links, sizeof(CodeTrace), order);
  board.sites = array_new(sizeof(int), 0);
  int i = 0, begin = 0;
  for (; i < routes->links && !routes->traces[i].load; ++i) {
    CodeTrace* trace = routes->traces + i;
    int start = pad_cell(&board, routes->pads[trace->to]);
    int goal = pad_cell(&board, routes->pads[trace->from]);
    int dx = start % board.width - goal % board.width;
    int dy = start / board.width - goal / board.width;
    int distance = abs(dx) + abs(dy);
    int limit = MAX(distance * 5, CLAMP(5000000 / routes->links, 80, 12000));
    int target = aim(&board, start, goal);
    // First reserve a clear channel for nearby pins. Relax the crossing
    // constraint in dense regions, then increase the bias toward the goal.
    int join = -1;
    if (distance <= 45) {
      join = connect_trace(&board, trace, start, goal, target, MIN(500, limit), 10);
    }
    if (join < 0) join = connect_trace(&board, trace, start, goal, target, limit, 12);
    if (join < 0) join = connect_trace(&board, trace, start, goal, target, 2 * limit, 28);
    if (join < 0) {
      join = connect_trace(&board, trace, start, goal, goal, MAX(1024, distance * 30), 80);
    }
    if (join >= 0) record(&board, trace, join, goal);
    if (i + 1 == routes->links || trace[1].load || trace[1].from != trace->from) {
      emit_tree(&board, routes, routes->traces + begin, i + 1 - begin);
      board.sites->len = 0;
      begin = i + 1;
    }
  }
  if (i < routes->links) bundle(&board, routes, i, gates, dragging);
  assign_tracks(&board, routes);
  for (int j = 0; j < routes->links; ++j) {
    CodeTrace* trace = routes->traces + j;
    if (trace->blocked || !trace->count) detour(&board, routes, trace);
  }
  array_free(board.sites);
  free(board.cells);
  free(board.heap);
}
