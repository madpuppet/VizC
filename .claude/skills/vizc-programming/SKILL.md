---
name: vizc-programming
description: Write, fix and build VIZC (.vc) programs for the vizcomp compiler. Use whenever code in the VIZC language is written, read or debugged.
---

# Programming in VIZC

VIZC is a small language with full reflection. `vizcomp` compiles `.vc` files to LLVM IR and links a Windows exe
with no C runtime (only `kernel32.dll`). The repo is `madpuppet/VizC`. `DEVELOPER.md` is the full reference,
and `tests/run/*.vc` are working examples. Check them when this skill doesn't cover something.

## Rules that catch people out

1. **Every statement and declaration ends with `;`.** That includes `};` after a struct, a function, a
   method, an enum, and after the block of `if`, `while`, `iterate`, `countup` and `countdown`.
   Plain `{ ... }` blocks inside a body don't need one.
2. **There are no implicit conversions.** Write `cast<T>(v)` for every conversion, even `u8 → i32` or
   `f32 → f64`. Both sides of an operator, and every assignment, argument and return value, must have
   exactly the target type. A literal is the only exception: it adapts if it fits (`u8 b = 10; x += 1;`).
   The C-style cast `(u8)x` is an error.
3. **Conditions must be `bool`.** Write `if (n != 0)`, not `if (n)`. `&&`, `||` and `!` only take bools.
4. **Bind references with `:=`.** `=` copies a value through a reference. `T &r;` starts empty;
   test it with `r.valid`. `r := nullptr;` empties one, and `nullptr` passed to a `T&` parameter is an empty reference.
5. **Pass strings, arrays, hashtables and function values by reference; structs either way.**
   - Strings, arrays, hashtables and function values can't be by-value parameters (`void g(string &s)`).
   - A struct or union parameter without `&` (`f32 len(Vec2 v)`) is a copy the function can change; the argument
     can be a `{ ... }` list. It follows the Windows x64 C convention (1/2/4/8 bytes in a register, else a pointer to
     a caller copy), so `extern`s can take C structs by value (`SDL_Color`), but only plain-data ones (no strings).
   - Functions return numbers, bools, enums, rawptrs, structs and unions (`Vec2 f() { return { 1.0, 2.0 }; };`),
     strings, `array<T>`s, hashtables and function values (`string f()`, `array<i32> g() { return { 1, 2 }; };`), or a
     reference to anything (`Node &find(i32 v)`, not to a local). Not static arrays. `return local;` moves it out.
   - Results can be read in place: `f() + "x"`, `g()[0]`, `make().items[0].name`, `iterate<i, x> g()`, `total(g())` with an
     `array<i32>&` parameter. They're freed when the statement ends, so they can't be changed, and
     `T &r := make().first();` is an error: store the result in a variable first.
   - Strings, function values, dynamic arrays and hashtables can be struct fields (call a function value with
     `job.work()`). The struct owns them: copies copy them, and they're freed with it. They start empty, with no default.
     A struct can hold an array of its own type. Strings can be array elements and hashtable items;
     arrays, hashtables and function values can't be held directly by another array or hashtable, so wrap them in a struct.
   - Reference fields (`Node &next;`) start empty, are bound with `:=` and own nothing.
   - Globals can hold all of these: `string gName = "x";`, `array<string> gList = { "a", "b" };`,
     `Callback gCb = [] (i32 x) { return x; };` (no captures), `hashtable<T> gMap;` (always starts empty). Starting
     values are constants, literals and `{ ... }` lists. They aren't freed when `main` returns.
   - Lambdas can capture all of these (`[name, tags, callback] () { ... }`). A capture is the lambda's own copy, freed with it;
     capture a `pointer` to share a variable. Don't replace a function value from inside its own running lambda.
6. **Heap objects:** `Node &n := new Node { 1, "one" };` (or `new T`, zeroed with defaults) and `delete n;`,
   which frees what it owns and empties `n`. `new` can only be bound (reference, reference field, `pointer`,
   `T&` argument, returned reference). `delete` takes a reference variable, reference field or `pointer`.
   `--debug` catches double deletes and deletes of non-new objects (exit 3) and lists leaks at exit.
7. **The language is missing several C features.** There are no pointers or `for`.
   Use `countup`/`countdown`/`while`/`iterate`, with `break;` and `continue;`.
   `switch` has no fall-through: each case ends at the next label (see Statements).
8. **Declaration order doesn't matter, and there are no headers.** `import "other.vc";` (top level, path
   relative to the importing file, then `-I<dir>` folders, then VizC's `lib`) brings in another file's structs, enums, function
   types, globals, functions and externs. Each file is read once even if imported repeatedly or in a circle.
   An imported file can't define `main`, and only program files go on the vizcomp command line.
9. **Strings, arrays and hashtables have methods, not properties.** Write `a.size()`, `a.capacity()`,
   `s.size()`, `s.hash()`. `a.size` without `()` is an error. (Struct fields, such as `reflect_type`'s
   `size`, are still read without `()`.)
   Built-in method names put `_` between words: `set_size`, `set_capacity`, `remove_unordered`, `ends_with`.

## Types

| Type | Notes |
| --- | --- |
| `i8 u8 i16 u16 i32 u32 i64 u64` | Wrap in their own width; `/ %` are signed or unsigned to match |
| `f32 f64` | IEEE floats; float to integer truncates |
| `bool` | `true`/`false`, 1 byte; `cast<i32>(b)`, `cast<bool>(n)` |
| `string` | An `array<u8>` with extra methods. Owns a heap buffer, with no 0 terminator; `+` joins, `+=` appends, copies duplicate, freed at scope exit. Has every array method (`s.size()`, `s.capacity()`, `s.append(b)`, `s.insert(i, b)`, `s.set_size(n)`, ...) plus `==` and `!=` (exact bytes), `s.hash()`, `s.lower()`, `s.upper()`, `s.trim()`, `s.starts_with(x)`, `s.ends_with(x)`, `s.equals_ignore_case(x)`, `s.find(x[, from])` (index or -1), `s.contains(x)`, `s.substring(start[, end])` (end excluded, clamped), `s.replace(a, b)`, `s.split(x)` (an `array<string>`), `s.to_i32()` (`i64 f32 f64` too; 0 if there's no number), and `s.cstr()` (a `rawptr` to the bytes followed by a 0, for C functions; never null; not on temporaries; stale once the string changes). `s[i]` is a byte (u8) you can read and write |
| `array<T,N>` | Static array: N packed elements; `{ ... }` must have exactly N values; `a.size()` is N |
| `array<T>` | Dynamic array: methods `a.size()`, `a.capacity()`, and more (see below) |
| `hashtable<T>`, `hashtable<T&>` | Items (or references) keyed by an `i64` hash; see below |
| `enum E { a, b = 5, c };` | Values written `E.a`, stored as `i32`; `enum F : u32 { ... }` picks the integer type. `E.count`, `E.max`. Comparisons, and `\| & ^ ~` (and `\|= &= ^=`) between values of one enum for flags; `cast<bool>(f & F.x)` tests a flag; no arithmetic. `E.from_string(text, e)` sets `e` to the entry named `text` (exact case) and is `true`, or is `false` and leaves `e` alone |
| `struct S { ... };` | Fields with constant defaults (`vec2 scale = { 1.0, 1.0 };` for structs and static arrays; not strings or anything else that owns memory), and methods; `S s = { a, b };`; pass and return by value (a copy) or pass by `&` |
| `V operator+(V &a, V &b) { ... };` | An operator on a struct, declared outside it, picked by the operand types (declare `V * f32`, `f32 * V` and `V * V` separately). Also `- * / % & \| ^ ~ << >> == != < > <= >= []`; `a += b` and `!=` come from `+` and `==`. `f32 &operator[](V &v, i32 i)` makes `v[i]` assignable |
| `union U { ... };` | Like a struct, but every field is at offset 0 and the size is the largest field's (C layout). Plain data only (no strings, dynamic arrays, hashtables, function values or `pointer`s); no field defaults, starts zeroed; `U u = { v };` sets the first field. Keep your own tag field to know which is in use |
| `function R Name(params);` | A function type; values are lambdas |
| `pointer` | Points at an object of any type and remembers the type (see below) |
| `rawptr` | A plain 8-byte C pointer (`void*`) for extern functions; `==`, `!=`, `.valid` only (see below) |
| `typedef H : rawptr;` | A distinct type with the base's layout (base: integer, float or `rawptr`). Never mixes with its base or another typedef without `cast<T>()` (literals still adapt). `rawptr` typedefs are C handles (`SDL_Window`): no `:=`, no `T &r := h;` |

On its own, an integer literal is `i32`, or `i64`/`u64` if it's too big for `i32`. A float literal is `f64`.
Hex literals look like `0xFF`. `'x'` is the integer literal 120 (one ASCII character or escape), for `s[i] == '/'`. String escapes are `\n \t \r \0 \\ \" \'` and `\xHH`.

## Syntax by example

```c
extern i32 MulDiv(i32 a, i32 b, i32 c);      // any kernel32 function; -luser32 etc. for others
i32 gCount = 3;                               // globals need constant initialisers

struct Counter
{
    i32 count = 5;
    void bump(i32 by) { count += by; };       // bare field names mean this.field
    i32 get() { return count; };
};

enum Colour { red, green, blue = green * 4 }; // entries can use earlier entries

function i32 Callback(i32);                   // a function type

i32 main()
{
    Counter c;                                // structs start at their field defaults
    c.bump(2);
    Counter &r := c;                          // reference: := binds, = copies through it
    i32 &maybe;                               // empty reference
    if (!maybe.valid) { maybe := c.count; };

    i32 base = 10;
    Callback add = [base] (i32 x) { return x + base; };   // captures are copies
    i32 v = add(5);                           // 15

    f64 ratio = cast<f64>(v) / 4.0;           // explicit conversion
    u8 small = cast<u8>(v);

    string name = "James";
    string msg = "hello " + name + "\n";
    i64 h = name.hash();                      // 64-bit FNV-1a; "Dog".hash() works too
    bool vc = name.lower().ends_with(".vc");   // string methods work on temporaries too
    name[0] = 106;                            // a string is an array<u8>: "james"
    name.append(33);                          // "james!"
    iterate<i, b> name { print("{:c}", b); };
    print("{} has {} items, ratio {:.2f}, hex {:#06x}\n", name, r.get(), ratio, v);
    string s = string.format("{:>8}|{:<5}|", name, Colour.blue);   // enums print by name

    array<i32,3> fixed = { 1, 2, 3 };
    array<i32> list = { 4, 5 };
    list.append(6);
    iterate<i, x&> list { x *= 2; };          // index first, then the item (& = by reference)
    countup<i> 0..fixed.size() - 1 { fixed[i] += 1; };   // inclusive end; "step 2" optional
    countdown<i> 10..0 step -5 { print("{} ", i); };  // 10 5 0
    while (v > 0) { v -= 4; };

    if (v < 0) { print("neg\n"); } elif (v == 0) { print("zero\n"); } else { print("pos\n"); };
    return 0;
};
```

## Statements

- `if (c) { } elif (c) { } else { };`: `elif` and `else` are optional.
- `while (c) { };`
- `switch (v) { case 1: ... case 2, 3: ... default: ... };` on an integer, enum (`case Colour.red:`) or
  string (`case "quit":`). Case values are constants, each used once. There's no fall-through, so `break;` is
  optional. Stacked labels (`case a: case b: ...`) share a body, and `case x: break;` does nothing. Ends with `};`.
- `break;` leaves the innermost `switch`, `while`, `countup`, `countdown` or `iterate`. Inside a switch it leaves
  the switch, not the loop around it.
- `continue;` goes on to the innermost loop's next pass (from inside a switch too, leaving the switch).
- `countup<i> first..last step n { };` counts up while `i <= last`; `n > 0`, default 1.
  `countdown<i> first..last step n { };` counts down while `i >= last`; `n < 0`, default -1.
  - `countup<u8 i> 0..7 { };` gives the index's type (any integer type); the bounds and step must be that type, or literals
    that fit. Without one, the index takes the bounds' type, or `i32` if they're all literals.
  - The bounds and step are read once.
  - Neither wraps past the type's min or max.
- `iterate<index, item> arr { };` gives copies, and `iterate<index, item&> arr { };` gives references.
  It works on static arrays, dynamic arrays and hashtables.
  `iterate arr fn;` calls `fn(index, item)`, in the same order as the block form. The function type must
  take `(i32 index, T &item)` or `(i32 index, T item)`.
- `x += v; -= *= /= <<= >>=` work on variables, fields, elements and references, and the target is worked
  out once, so it can hold calls: `t.find(h).value += 1;`, `a[next()] += 2;`. `s += x` appends in place.
- `v << s` and `v >> s` work on any integer type. `s` is a `u8`, so cast others: `v >> cast<u8>(n)`.
  `>>` keeps the sign for signed types. Shifting by the width or more gives 0 (or -1 for a negative `>>`).

## Arrays

- `a[i]` takes any integer index, and every index is bounds-checked. A bad one prints an error and exits
  with code 3.
- Dynamic array methods take `i32` counts and indexes:
  - `append(v)` and `insert(i, v)` double the capacity when the array is full, to at least 4.
  - `set_size(n)` zeroes any new elements.
  - `remove(i)` shifts the later elements down (keeps order); `remove_unordered(i)` moves the last
    element into slot `i` (faster). A removed element that owns memory is freed.
  - `set_capacity(n)`, `clear()` (keeps the buffer) and `free()`.
- Elements can be numbers, bools, enums, strings, structs or static arrays, but not dynamic arrays,
  hashtables or function values.
- `{ ... }` fills a static array, a dynamic array or a struct. For a struct the values go to its fields in
  order, and any fields left out keep their defaults. Lists nest, as in `Person p = { { "Ada", "L" }, 36 };`.
  They also work as the value of `append`, `insert` and `=`.
- Strings inside structs and arrays are copied with them and freed with them.
- A string is an `array<u8>` with extra methods, so it has all of the methods above, with `u8` values.
  `string` and `array<u8>` are different types, but a reference to one can refer to the other
  (`string &text := bytes;`), so `file_read` can fill a string.

## Hashtables

```c
struct Item { string name; i32 value; };
hashtable<Item> items;                        // hashtable<Item&> holds references instead
Item dog = { "Dog", 5 };
items.insert(dog.name.hash(), dog);             // copies dog; the same hash again replaces the item
items.insert("Cat".hash(), { "Cat", 9 });
Item &found := items.find("Dog".hash());        // empty reference if the hash isn't there
if (found.valid) { found.value += 1; };
bool has = items.contains("Yak".hash());
bool gone = items.remove("Cat".hash());         // true if it was there
iterate<i, it&> items { print("{} {}\n", it.name, it.value); };   // in no particular order
```

- Hashes are `i64`. `t.size()` is the number of items and `t.capacity()` the number of slots. The capacity doubles,
  starting at 8, when the table would be more than 3/4 full.
- `t.find(h)` can be used directly (`t.find(h).value = 3;`). If the hash isn't there, using the result
  crashes, or reports and exits with code 3 in a `--debug` build. Check it with `.valid` or `contains` first.
- `clear()` keeps the buffer, `free()` releases it, and `b = a;` copies every item.
- Hashtables can be locals, references and reference parameters only.
- `heapAllocations()` returns the number of live heap blocks. Tests end with it, to show that nothing
  leaked.

## Pointers

```c
i32 count = 41;
pointer p;                    // empty: p.valid is false
p := count;                   // := points it at any variable, field, element or reference's object
print("{}\n", p.type.name);   // "i32": p.type is the reflect_type& of what it points at
i32 &n := p;                  // the type is checked when it runs: n refers to count
f64 &f := p;                  // p doesn't point at an f64, so f is empty
if (!f.valid) { print("not an f64\n"); };
```

- A pointer is 16 bytes: the object's address, then its `reflect_type`'s address.
- Binding a reference to a pointer (`:=`, or passing it to a `T&` parameter) gives an empty reference if the
  type doesn't match. Always check `.valid` unless the type is certain.
- `=` only copies another pointer. A pointer can't point at a temporary, and it can't be compared, printed
  or used in arithmetic.
- It doesn't keep its object alive, just like a reference.
- `pointer p := new(t);` makes an object of a type known only at run time, from a `reflect_type& t`, at its default
  value (empty if t is empty or can't be made); `delete p;` frees it. It can only be bound to a pointer.
- `p.member(i)` is a pointer to field i of p's struct (in `p.type.members` order, a reference field gives its target),
  and `p.item(i)` a pointer to item i of p's array; each is empty if there's no such field or item. Use these with
  `new(t)` to read and fill objects through reflection instead of `rawptr` and byte offsets, which are for C.

## Interfaces

```c
interface Shape { f32 area(); void grow(f32 by); };       // method signatures only
struct Circle : Shape { f32 r = 1.0; f32 area() { return 3.0 * r * r; }; void grow(f32 by) { r += by; }; };
void report(Shape s) { print("{} {}\n", s.type.name, s.area()); };
Circle c = { 2.0 };
Shape s := c;              // bind with := (refers to c, copies nothing); Shape s = c; is an error
s.grow(1.0);               // Circle.grow on c, through the vtable
report(c);                 // a struct binds to a Shape parameter, array<Shape> element, field or return value
Circle &back := s;         // checked downcast: empty if s isn't a Circle
pointer p := s;            // the object, typed as Circle
```

- A struct lists what it implements (`struct C : Shape, Named { ... };`); its methods must match the signatures exactly.
  No inheritance, nothing added to the struct.
- An interface value is 16 bytes like a `pointer`: `s.valid`, `s.type` (the object's `reflect_type&`), `s := nullptr;`,
  `delete s;`. It can't bind a temporary, and doesn't keep its object alive.
- Interface to interface goes through the struct: `Circle &c := s; Named n := c;`.

## Volatile, the C64 and the Amiga

- `volatile T` on a variable, global, field, parameter or reference makes every read and write happen, in order (hardware
  registers, not threads). A reference to something volatile must be `volatile T &`. Use elements and fields one at a time.
- A global reference can have a constant address: `volatile u8 &border := cast<rawptr>(0xD020);`.
- `vizcomp game.vc --target c64` builds a `.prg` (needs llvm-mos in VizC's `tools\llvm-mos`). No heap: no string variables, `array<T>`, hashtables, lambdas,
  `new`, pointers, interfaces, threads, files or reflection. `print` takes plain `{}`s. Prefer `u8` and `u16`, loop indexes too.
- `import "c64.vc";` has `vic`, `sid`, `cia1`, `cia2`, `screen`, `colour_ram`, `sprite_load/show/move/hide`, `joystick(2)`,
  `sid_start/envelope/play/release/note`, `wait_frame`, `put_char`, `peek`, `poke`. See `examples/c64/sprites.vc`.
- `vizcomp game.vc --target amiga -o game` builds an AmigaDOS program (`-o game.adf`: a bootable floppy disk with it) for a 68000 (needs GCC in VizC's `tools\m68k-amiga-elf`). Everything works
  but `--profile`, stack traces, and C functions that take or return structs by value. Threads share one CPU, have 16 KB stacks
  (`-DVIZC_THREAD_STACK=n`) and stop while the program has the hardware. Big endian, 4-byte
  pointers, alignment at most 2. Floats and 64-bit integers are slow: prefer `i32`. `rawptr` casts to and from `u32` too.
- `import "amiga.vc";` has `system_take/give`, `custom` (the registers), `chip_alloc`, `bitmap`, `copper`, `blit_clear/copy/object`,
  `sprite_make/move`, `joystick(2)`, `mouse_left`, `mouse_tracker`, `sound_play/stop/volume`, `wait_frame`, `wait_line`. What the chips read
  has to be in chip memory. No files, timers or output between `system_take` and `system_give`. See `examples/amiga/balls.vc`.

## Raw C pointers

```c
extern rawptr GetProcessHeap();
extern rawptr HeapAlloc(rawptr heap, u32 flags, u64 bytes);
rawptr heap = GetProcessHeap();
rawptr mem = HeapAlloc(heap, 8, 64);
if (mem.valid) { print("{}\n", mem); };     // prints the address in hex, e.g. 0x1a2b3c0
```

- `rawptr` is any C pointer, 8 bytes, starting null, for what C functions take and return.
- `p := x;` stores x's address (a variable, field, element or a reference's object; not a temporary).
  `T &r := p;` or passing `p` to a `T&` parameter refers to whatever is at that address, **unchecked**: the
  type is the programmer's promise, as with a C cast. A null rawptr gives an empty reference.
- Only `=`, `:=`, `==`, `!=` and `.valid` (non-null) work on it. `cast<u64>(p)` / `cast<i64>(p)` give the address
  and `cast<rawptr>(n)` makes one from an `i64`, `u64` or literal (`cast<rawptr>(0)` is null). A literal
  never converts to a rawptr on its own: `rawptr p = 0;` is an error. `nullptr` is the null rawptr (or handle, or
  empty `pointer`): `rawptr p = nullptr;`, `p == nullptr`, `f(nullptr)`; it never becomes a number or bool.
- It can be a local, global, field, element, hashtable item, capture, parameter and return value.

## Files and folders

Built in (Windows so far). Every function returns a `file_error_code` (`Success`, `UnknownPath`, `Failure`).

```c
file h;                                       // the native handle; h.is_open() tests it
if (file_open("out.txt", file_open_mode.Create, h) == file_error_code.Success)   // Read, Create, Append
{
    array<u8> bytes = { 72, 105, 10 };
    file_write(h, bytes);
    fprint(h, "{} + {} = {}\n", 1, 2, 3);     // like print, into the file
    file_close(h);                            // h is empty again
};
bool exists;
i64 size;
dir_entry_type type;                          // File or Folder
file_exists("out.txt", exists, size, type);   // exists false if nothing's there; a folder has size 0
if (file_open("out.txt", file_open_mode.Read, h) == file_error_code.Success)
{
    array<u8> got;
    i64 n;
    file_read(h, size, got, n);               // got is resized to the n bytes read
    file_seek(h, file_seek_mode.Start, 0);    // Start, Current, End; the offset is an i64
    file_close(h);
};
dir folder;
string name;
if (dir_open(".", folder) == file_error_code.Success)
{
    while (dir_getnext(folder, name, type) == file_error_code.Success) { print("{} {}\n", type, name); };
    dir_close(folder);                        // dir_getnext returns Failure after the last entry
};
file_erase("out.txt");
```

- Paths are UTF-8 strings, and literals work.
- `file` and `dir` are native handles passed by reference (`file &f`). They start empty and copy like numbers,
  and can't be compared, printed or used in arithmetic; `f.is_open()` is the only method.
- `fprint(f, fmt, args...)` returns a `file_error_code`, and `fprint(f, s)` writes a string as it is.
- `file_read` can fill a string directly (`string text; file_read(h, size, text, n);`).
- A result can be ignored, as in `file_close(h);`.
- Compare names with `name == "x.txt"`, `name.lower().ends_with(".txt")` or `s[i] == '.'`.
  `examples/print_vc_files.vc` is a complete program that lists a folder and reads files.
- `examples/sdl3/sdl3.vc` wraps part of SDL3 (externs, flag enums, `SDL_Event` as a union, typedef handles such as `SDL_Window`) and
  `examples/sdl3/sdl3_ttf.vc` wraps SDL3_ttf's text engine for drawing text, and
  `examples/sdl3/bouncing_quad.vc` uses both; build with `vizcomp examples\examples.vzp run_bouncing_quad` (needs the SDL3 and SDL3_ttf .lib/.dll
  in `third_party\SDL3\lib\x64` or `SDL3_DIR`). C structs go to externs as `T&` parameters, C strings as `s.cstr()`.

### Named pipes

```c
file server;                                  // a pipe end is a file: fprint, file_write, file_close work on it
pipe_create("my-app", server);                // \\.\pipe\my-app (a name starting with \\ is used as it is)
pipe_accept(server);                          // waits for a client; pipe_disconnect(server) to take the next
file client;
pipe_connect("my-app", 1000, client);         // UnknownPath if there's no such pipe; waits up to 1000 ms if busy
array<u8> got;
i64 n;
pipe_read(client, 4096, got, n);              // waits for at least one byte, gives what's there; Failure once closed
i64 waiting;
pipe_available(client, waiting);              // bytes waiting, without waiting
```

- `dir_open("\\\\.\\pipe\\", d)` lists the machine's pipes.

## Output and formatting

- `print("fmt", args...)` and `string.format("fmt", args...)` work like C++ `std::format`.
  - `{}` takes the next argument, and `{0}` picks one by number. `{{ }}` print braces.
  - A spec is written `{:[[fill]align][sign][#][0][width][.precision][type]}`.
  - Integers take the types `d x X b B o c`, floats `f e g`, strings `s`, and bools `s` or an integer type.
  - Enums print their entry name, or the number with `{:d}`.
  - The format string must be a literal. Mismatched specs or argument counts are compile errors.
  - `print(str)` with a single string variable prints it as it is.
- `print` and `string.format` are the only output. There are no `printI32`, `printString`, `printNewline`
  and so on: write `print("{}\n", n);`. `exitProcess(code)` exits at once.

## Threads

```c
struct Worker { atomic<i64> &total; void run() { countup<i> 1..1000 { total.add(cast<i64>(i)); }; }; };
atomic<i64> total;
Worker w;
w.total := total;
thread t;
t.start(w.run, "worker");                // a method taking nothing, returning void or i32; the name is optional
thread t2;
t2.start([] () { sleep_ms(10); });        // or a lambda (a thread_function) or a function value
i32 r = t.join();                         // the method's i32 result (0 for void); t.join(100) -> bool; t.running()
mutex m;
lock (m) { ... };                         // unlocks on every exit; recursive: the holder can lock again (it counts)
semaphore s = { 0, 10 };                  // count, max (0: no limit); s.signal(), s.signal(n), s.wait(), s.wait(ms) -> bool
atomic_flag busy;                         // while (busy.test_and_set()) { cpu_pause(); }; ... busy.clear();
thread_context &ctx := thread_context.current();   // index (0 = main), os_id, name, pointer user
```

- `atomic<T>` (integers, bool, rawptr): `load`, `store`, `exchange`, `compare_exchange(expected, desired)`
  (bool), and for integers `add`, `sub`, `and`, `or`, `xor` (they return the old value). All seq_cst.
- **thread, mutex, semaphore, atomic<T>, atomic_flag can't be copied**, nor can structs holding them: use them in
  place (locals, fields, static arrays, globals except thread, `new`) or by reference. They can't be captured,
  passed or returned by value, or be dynamic-array or hashtable items. Lambdas reach shared data through a
  captured `pointer` (`pointer p := total;` then `atomic<i64> &t := p;` inside).
- A thread going out of scope is joined; `main` waits for any still running. Data races aren't detected.
- `cpu_count()`, `cpu_pause()`, `thread_yield()`, `sleep_ms(ms)`.
- `lib/jobs.vc` is a job system: `import` it, then `job_system jobs; jobs.start(0);`,
  `job_group g; jobs.run(g, [i] () { ... });`, `g.wait();` (helps run jobs), `jobs.stop();` (always call it).

## Standard library

`import "std/math.vc";` works anywhere, as vizcomp looks in VizC's `lib` folder last. Read the file for what's there; don't write
these again in a program, and don't declare a name that an imported file has.

- `std/math.vc`: C's `sinf cosf tanf asinf acosf atanf atan2f sqrtf powf expf logf log2f log10f floorf ceilf fmodf` (without the f for `f64`),
  `PI TWO_PI HALF_PI`, `min_f32 max_i32 abs_f32 clamp_i32 sign_f32 lerp_f32` (with the type in the name), `round_to_i32`, `remap_range`,
  `deg_to_rad`, `wrap_angle`, `angle_delta`, `lerp_angle`.
- `std/vector.vc`: `vec2 vec3 vec4` (`f32` `x y z w`, operators, `dot`, `cross`, `length()`, `normalized()`, `lerp`), `ivec2 ivec3 ivec4`, `rect`, `volume`.
- `std/matrix.vc`: `mat4x4` (row vectors: `v * m`; `a * b` applies a first), `mat_identity mat_translate mat_scale mat_rotate mat_inverse
  mat_look_at mat_perspective mat_ortho`. Imports the two above.
- `std/random.vc`: `Rng rng; rng.seed(n);` then `rng.range(1, 6)` (both included), `below(n)`, `unit()`, `range_f32(a, b)`, `chance(percent)`.
- `std/json.vc`: `json_parse(text, doc)` into a `Json` (`kind`, `text`, `items`, `find(key)`, `text_of(key)`, `write()`), and `json_quote(s)`.
- `std/text.vc`: `text_tokens`, `hex_to_u64`, `utf8_to_codes`, `utf8_append`, `string_from_c`, `path_split`, `path_join`, `path_filename`.

## Vulkan

- `lib/vulkan.vc` is Vulkan 1.3 with C names (read the comment at its top). Link `-lvulkan-1 -L%VULKAN_SDK%\Lib`; EXT
  functions also need `lib/vulkan_ext.c` on the command line and `vk_load_extensions(instance);`. It's generated: change
  `tools/vkgen/vkgen.py`, never the files. `examples/vulkan/gpu_info.vc` is a complete program.
- `sType` is set by default. Pointer parameters are references (`nullptr` for none, `items[0]` for an array), pointer
  fields bind with `:=`, and `pNext`, C strings and arrays of pointers are `rawptr`.
- Flags and flag bits are one enum: `VkBufferUsageFlags.VK_BUFFER_USAGE_TRANSFER_DST_BIT`. No flags: `cast<VkDependencyFlags>(0)`.

## Reflection

- `x.reflect`, or `MyStruct.reflect` on a type name, gives a read-only `reflect_type &`. The expression
  isn't evaluated.
- Its fields are `id`, `name`, `type` (a `ReflectionType` enum, e.g. `ReflectionType.struct`), `size`
  and `count`. The rest depend on the kind of type:
  - Arrays: `itemType` (a `reflect_type&`, empty for non-arrays).
  - Structs: `members`, each with `name`, `type` and `offset`. Unions too (`ReflectionType.union`), with every offset 0.
  - Enums: `entries`, each with `name` and `value`.
  - Function types: `returnType` and `params`, each with `name`, `type` and `isRef`.
  - Structs: `methods`, each with `name`, `id`, `returnType`, `returnsRef` and `params`.
- `reflect_types()` is every type the file knows, as an `array<reflect_type>` in id order
  (`iterate<i, t&> reflect_types() { ... };` or `array<reflect_type> &all := reflect_types();`).
- `globals` is an implicit struct with a reference field per global (`globals.count = 3;`, `dump(globals);`);
  `globals.reflect.members` lists the globals and `globals.reflect.methods` the file's functions.
- `vizcomp app.vc --profile`: each function sets `heat_map[m.id]` (a read-only `array<u8>`) to 255 when called, and
  `vizc_frame()` counts every non-zero byte down by one. Without `--profile`, `heat_map` is empty and ids are -1.
- It also times calls: each call adds its ticks (entry to exit, callees included) to its function's total for the
  frame, and one to its count; `vizc_frame()` publishes the totals in `profile_map` (a read-only `array<i64>`, by `m.id`)
  and the counts in `call_map` (`array<u32>`), and restarts both at 0. `spike_map` (a read-only `array<i64>`) keeps the
  most `profile_map` has held for each function; `clear_spikes()` starts it again at 0.
- `timer_now()` is the performance counter in ticks (`i64`), and `timer_ticks_per_second()` converts it.
- The live inspector attaches to a `--profile` build, which serves it the live inspector (`examples/inspector`, a VIZC + SDL3 app) on
  `\\.\pipe\vizc-<pid>-<program>`: threads, globals, `new` objects, heat map, profile, pause/step at `vizc_frame()`.
  `inspect(x);` / `inspect(x, "name");` add a variable, field or element to its watched values (not a temporary);
  `uninspect(x);` removes it (do that before a watched local goes out of scope). `lib/inspect_client.vc` is a client.
- To find what makes a program slow, build `examples\examples.vzp inspector_mcp` and run `build\examples\inspector_mcp.exe profile seconds=5`
  while it runs (`tools` lists the rest: `callers`, `call_tree`, `compare`, `read_value`, `set_value`, ...). It's also an MCP server.
- Use reflection structs only by reference, as in `reflect_type &t := x.reflect;` and `iterate<i, m&> t.members`.
  - Copy a name before passing it to your own `string&` parameter. `print` can read it directly.
  - Fields and enum entries can't be called `reflect` or `valid`.

## Debugging helpers

- `dump(x);` prints any value with field names (references followed, cycles shown as `<see #k>`).
- `assert(cond);` / `assert(cond, "msg");` stop a `--debug` build with the place and the stack (exit 3);
  release builds skip them entirely. `breakpoint();` stops in an attached debugger.
- `string s = stacktrace();` lists the VIZC functions on the stack (needs `--debug` or `-g`).
- `--debug` builds have a PDB: debug `.vc` files in Visual Studio, VS Code (cppvsdbg) or WinDbg.

## Building and running

```
vizcomp app.vc                    # release build (default): -O2, no checks -> app.exe
vizcomp app.vc --debug            # debug build: -O0, every reference use checked, app.pdb for debuggers
vizcomp app.vc -g                 # release build with a PDB (debug builds always have one)
vizcomp a.vc b.vc -o build\app.exe
vizcomp app.vc -o app.ll          # IR only: a quick compile check that works anywhere
vizcomp app.vc --list --map       # keep the .ll and write the linker map
vizcomp app.vc --force            # build even if no source, import, option or tool changed (otherwise that is skipped, by app.exe.dep)
vizcomp game.vzp run_release      # build a target of a project file, and the targets it depends on
vizcomp app.vc --debug --run      # build, then run it if it built (exit code is the program's); -- args... after
```

- A project file (`.vzp`) has targets: `target run_game : game { flags = --debug, --run; };`. Fields: `sources`, `output` (`.exe`,
  `.lib`, `.ll`), `depends`, `libs`, `imports`, `flags`, `copy` (DLLs), `args`, `run_in`, and `command`/`inputs` for other tools. `: base`
  starts with another target's fields, `default = name;` is the target built when none is named, `NAME ?= value;` sets a variable, and
  `$(NAME)` is one or an environment variable. Paths are relative to the file. `--targets` lists them. See "Project files" in
  `DEVELOPER.md`, and `examples/examples.vzp`.
- Errors look like `file(line,col): error: ...`.
- At run time, a bad index, a bad loop step, an empty reference (debug builds only) or a call to an
  empty function value prints `vizc: ...` and exits with code 3.
- Tests: `tests\run_tests.ps1`.
  - A `tests\run\X.vc` must print exactly `X.expected`. Put `// exit: N` on a line for a non-zero exit
    code, `// flags: --debug` to pass options, and `// args: ...` for the program's command line.
  - A `tests\errors\X.vc` starts with `// expect: <message>`.
- On a non-Windows machine, build vizcomp with `g++ -std=c++20 vizcomp/src/*.cpp -o vizcomp`, then use
  `-o file.ll` to check that a program compiles.

## Writing a program

1. Put `i32 main() { ...; return 0; };` in one file. Its return value is the exit code. For the command line, use
   `i32 main(array<string> args)`: `args[0]` is the program, then each argument as a UTF-8 string (split like the
   Microsoft C runtime does, with `"quotes"` for spaces).
2. Declare structs, enums and function types anywhere in the file.
3. Use `print` with `{}` for output.
4. Add a `cast<T>()` wherever two types differ.
5. Add the trailing `;` after every `}` that closes a declaration or statement.
6. Compile with `--debug` while developing.

A complete program that uses most of the language is in `.claude/skills/vizc-programming/example.vc`, and it is also tested
as `tests/run/skill_example.vc`.
