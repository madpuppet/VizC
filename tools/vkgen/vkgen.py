"""Generates lib/vulkan.vc and lib/vulkan_ext.c, VIZC's Vulkan bindings, from the Vulkan registry (vk.xml).

  python tools/vkgen/vkgen.py                     uses $VULKAN_SDK's vk.xml
  python tools/vkgen/vkgen.py path/to/vk.xml
  python tools/vkgen/vkgen.py --check check.c     also writes a C program that checks the bindings against the C headers

To bind more, change API or EXTENSIONS below and run it again, then refresh tests/run/vulkan_layout.expected:
  clang -I$VULKAN_SDK/Include check.c -o check && ./check > tests/run/vulkan_layout.expected
(compiling check.c checks every enum and constant, and its output is every struct's size and field offsets).

The output is the same on every platform: it has no window-system types, so get a surface from SDL_Vulkan_CreateSurface.
"""
import argparse
import os
import re
import sys
import textwrap
import xml.etree.ElementTree as ET

API = (1, 3)  # core Vulkan up to this version
EXTENSIONS = [
    "VK_KHR_surface",
    "VK_KHR_swapchain",
    "VK_EXT_debug_utils",
    "VK_EXT_robustness2",
    "VK_EXT_extended_dynamic_state",
    "VK_EXT_extended_dynamic_state3",
    "VK_EXT_mesh_shader",
]
# The Vulkan loader library exports core Vulkan and these, so they link directly. The rest go through vulkan_ext.c.
LOADER_EXPORTS = {"VK_KHR_surface", "VK_KHR_swapchain"}

# VIZC's words: a field or parameter with one of these names gets a _ after it.
RESERVED = set("""i8 u8 i16 u16 i32 u32 i64 u64 f32 f64 void struct return extern this function string if elif else true
    false bool array cast iterate countup countdown while enum typedef nullptr new delete atomic hashtable pointer union
    switch case default break continue import interface lock reflect valid rawptr file dir thread""".split())

# C type -> VIZC type. Vulkan's names for plain numbers (VkDeviceSize, VkBool32, ...) become those numbers.
PLAIN = {
    "void": "void", "char": "u8", "float": "f32", "double": "f64", "size_t": "u64", "int": "i32",
    "int8_t": "i8", "uint8_t": "u8", "int16_t": "i16", "uint16_t": "u16",
    "int32_t": "i32", "uint32_t": "u32", "int64_t": "i64", "uint64_t": "u64",
}
C_TYPE = {"u8": "unsigned char", "i32": "int", "u32": "unsigned", "i64": "long long", "u64": "unsigned long long",
          "f32": "float", "f64": "double", "void": "void"}


def for_vulkan(node):
    """vk.xml also describes Vulkan SC: whether this node is for plain Vulkan."""
    api = node.get("api")
    return api is None or "vulkan" in api.split(",")


class Generator:
    def __init__(self, path):
        self.root = ET.parse(path).getroot()
        self.types = {}
        for t in self.root.findall("types/type"):
            if for_vulkan(t):
                self.types[t.get("name") or t.findtext("name")] = t
        self.commands = {}
        for c in self.root.findall("commands/command"):
            if for_vulkan(c):
                self.commands[c.get("name") or c.findtext("proto/name")] = c
        self.enums, self.enum_bits, self.constants = {}, {}, {}
        for e in self.root.findall("enums"):
            if e.get("type") in ("enum", "bitmask"):
                self.enums[e.get("name")] = {x.get("name"): self.enum_value(x) for x in e.findall("enum") if not x.get("alias")}
                self.enum_bits[e.get("name")] = int(e.get("bitwidth") or 32)
            else:
                for x in e.findall("enum"):
                    if x.get("value"):
                        self.constants[x.get("name")] = (x.get("type"), x.get("value"))
        # XFlagBits -> XFlags: VIZC has one enum for both, named after the flags.
        self.flags_of = {}
        for name, t in self.types.items():
            bits = t.get("requires") or t.get("bitvalues")
            if t.get("category") == "bitmask" and bits:
                self.flags_of[bits] = name

        self.handles, self.funcpointers, self.enum_decls, self.structs = [], [], [], []
        self.seen = set()
        self.needed_types, self.needed_commands = [], {}
        self.header_version = self.types["VK_HEADER_VERSION"].find("name").tail.strip()
        for f in self.root.findall("feature"):
            number = tuple(int(n) for n in f.get("number").split("."))
            if for_vulkan(f) and number <= API:
                self.require(f, None)
        found = {x.get("name"): x for x in self.root.findall("extensions/extension")}
        for name in EXTENSIONS:
            if name not in found:
                sys.exit(f"vkgen: no extension {name} in the registry")
            self.require(found[name], name)

    @staticmethod
    def enum_value(x):
        return int(x.get("value"), 0) if x.get("value") else 1 << int(x.get("bitpos"))

    def require(self, node, extension):
        """Notes what a Vulkan version or an extension adds."""
        for q in node.findall("require"):
            # (an extension's "depends" blocks add what it offers together with another extension)
            if not for_vulkan(q) or (extension and not self.depends_met(q.get("depends"))):
                continue
            for t in q.findall("type"):
                self.needed_types.append(t.get("name"))
            for c in q.findall("command"):
                self.needed_commands.setdefault(c.get("name"), extension)
            for e in q.findall("enum"):
                if not e.get("extends") or not for_vulkan(e) or e.get("alias"):
                    continue
                if e.get("offset"):
                    number = int(e.get("extnumber") or node.get("number"))
                    value = 1000000000 + (number - 1) * 1000 + int(e.get("offset"))
                    if e.get("dir") == "-":
                        value = -value
                else:
                    value = self.enum_value(e)
                self.enums.setdefault(e.get("extends"), {})[e.get("name")] = value

    @staticmethod
    def depends_met(depends):
        if not depends:
            return True

        def have(m):
            if "::" in m.group():  # a feature bit of the extension's own
                return "True"
            version = re.fullmatch(r"VK_VERSION_(\d+)_(\d+)", m.group())
            return str(tuple(map(int, version.groups())) <= API if version else m.group() in EXTENSIONS)
        expr = re.sub(r"[\w:]+", have, depends.replace(",", "|").replace("+", "&"))
        if re.sub(r"True|False|[|&()]", "", expr):
            sys.exit(f"vkgen: can't read depends=\"{depends}\"")
        return eval(expr)

    # ------------------------------------------------------------------ types

    def base(self, name):
        """The VIZC name of a C type, after declaring it if it's new. None for a type the registry doesn't describe."""
        if name in PLAIN:
            return PLAIN[name]
        t = self.types.get(name)
        if t is None or (t.get("category") is None and not t.get("alias")):
            return None
        if t.get("alias"):
            return self.base(t.get("alias"))
        if t.get("category") == "basetype":
            return PLAIN.get(t.findtext("type"))
        if name in self.flags_of:
            return self.base(self.flags_of[name])
        if name not in self.seen:
            self.seen.add(name)
            self.declare(name, t)
        return name

    def declare(self, name, t):
        category = t.get("category")
        if category == "handle":
            self.handles.append((name, "u64" if "NON_DISPATCHABLE" in t.findtext("type") else "rawptr"))
        elif category == "funcpointer":
            self.funcpointers.append(name)
        elif category == "enum":
            unsigned = "FlagBits" in name
            self.enum_decls.append((name, ("u" if unsigned else "i") + str(self.enum_bits.get(name, 32)), self.enums.get(name, {})))
        elif category == "bitmask":
            bits = t.get("requires") or t.get("bitvalues")
            self.enum_decls.append((name, "u64" if t.findtext("type") == "VkFlags64" else "u32", self.enums.get(bits, {})))
        elif category in ("struct", "union"):
            fields = [self.variable(m) for m in t.findall("member") if for_vulkan(m)]
            self.structs.append((category, name, fields))
        else:
            sys.exit(f"vkgen: don't know how to declare {name} ({category})")

    def variable(self, m, parameter=False):
        """A struct member or a function parameter: (VIZC type, &, VIZC name, default, C name)."""
        c_name, c_type = m.findtext("name"), m.findtext("type")
        for c in m.findall("comment"):
            m.remove(c)
        text = "".join(m.itertext())
        if re.search(r":\s*\d+\s*$", text):
            sys.exit(f"vkgen: {c_name} is a bitfield, which VIZC doesn't have")
        stars = text.count("*")
        dims = [self.constants.get(d, (None, d))[1] for d in re.findall(r"\[([^\]]+)\]", text)]
        kind = self.base(c_type)
        if kind is None:
            if not stars:
                sys.exit(f"vkgen: {c_name} has type {c_type}, which the registry doesn't describe")
            kind = "void"
        ref = ""
        if re.search(r"void\s*\*\*", text):
            kind, ref = "rawptr", "&"  # void** ppData: where to put a pointer
        elif stars >= 2 or (stars and kind in ("void", "u8")) or (dims and parameter):
            kind = "rawptr"  # void*, C strings, arrays of pointers
        elif stars:
            ref = "&"
        if not parameter:
            for d in reversed(dims):
                kind = f"array<{kind},{d}>"
        default = None
        if c_type == "VkStructureType" and m.get("values"):
            default = f"VkStructureType.{m.get('values')}"
        return kind, ref, c_name + ("_" if c_name in RESERVED else ""), default, c_name

    def collect(self):
        wanted = ("handle", "enum", "bitmask", "struct", "union")
        for name in self.needed_types:
            t = self.types.get(name)
            # VkBaseInStructure and VkBaseOutStructure are for walking pNext chains; the others are used by something
            if t is not None and not t.get("alias") and t.get("category") in wanted and name not in self.flags_of:
                self.base(name)
        self.functions = []
        for name, extension in self.needed_commands.items():
            c = self.commands[name]
            if c.get("alias"):
                continue
            proto = c.find("proto")
            c_ret = proto.findtext("type")
            ret = "rawptr" if c_ret.startswith("PFN_") or "*" in "".join(proto.itertext()) else self.base(c_ret)
            params = [self.variable(p, True) for p in c.findall("param") if for_vulkan(p)]
            self.functions.append((ret, name, params, extension))

    def constant(self, name):
        """(VIZC type, value) of an API constant such as VK_WHOLE_SIZE, whose C value may be (~0ULL)."""
        c_type, text = self.constants[name]
        kind = PLAIN[c_type]
        if kind == "f32":
            return kind, text.rstrip("Ff")
        m = re.fullmatch(r"\(~(\d+)U(LL)?\)", text)
        return kind, str((1 << (64 if m.group(2) else 32)) - 1 - int(m.group(1))) if m else text.strip('"')

    # ------------------------------------------------------------------ output

    def write_vizc(self):
        out = []

        def section(title):
            out.append(f"\n// {'-' * 66} {title}\n")

        out.append(textwrap.dedent(f"""\
            // vulkan.vc: Vulkan {API[0]}.{API[1]} for VIZC. Generated by tools/vkgen/vkgen.py from the Vulkan registry (vk.xml, header
            // version {self.header_version}, Copyright The Khronos Group Inc., Apache-2.0 or MIT). Don't edit it: change the generator and run it again.
            //
            //   import "vulkan.vc";                  (the path from your file, or -I<VizC>/lib)
            //
            // Link with the Vulkan loader: -lvulkan-1 -L%VULKAN_SDK%\\Lib on Windows, -lvulkan elsewhere. Names are the C ones, with:
            // - Handles are types of their own (VkDevice, VkBuffer), so mixing them up doesn't compile. A new one is empty (0).
            // - A pointer to a struct or number is a reference. Pass the first element of an array (devices[0]), and nullptr for
            //   none. A pointer field is bound with := (info.pApplicationInfo := app;).
            // - void*, C strings and arrays of pointers are rawptr: name.cstr(), or info.pNext := features;. void** is rawptr &.
            // - sType has the right value from the start.
            // - XFlagBits and XFlags are one enum here, XFlags: VkImageUsageFlags.VK_IMAGE_USAGE_SAMPLED_BIT. Combine them with |.
            // - Something that moved into core Vulkan or from EXT to KHR has only its newest name.
            // - VkDeviceSize and VkDeviceAddress are u64, and VkBool32 is u32 (VK_TRUE or VK_FALSE).
            //
            // Includes the extensions {', '.join(EXTENSIONS[:3])},
            // {', '.join(EXTENSIONS[3:])}.
            // Functions of the EXT ones (marked below) also need vulkan_ext.c on vizcomp's command line, and a call to
            // vk_load_extensions once the instance exists.
            //
            // There's nothing here for a particular window system: SDL_Vulkan_CreateSurface makes the surface."""))

        section("constants")
        out.append("// Treat these as read-only.")
        for minor in range(API[1] + 1):
            out.append(f"u32 VK_API_VERSION_{API[0]}_{minor} = {API[0] << 22 | minor << 12};")
        names = [n for n in self.needed_types + [e.get("name") for e in self.constant_uses()] if n in self.constants]
        for name in dict.fromkeys(names):
            kind, value = self.constant(name)
            out.append(f"{kind} {name} = {value};")
        self.used_constants = list(dict.fromkeys(names))

        section("handles")
        out += [f"typedef {name} : {kind};" for name, kind in self.handles]
        section("C function pointers")
        out += [f"typedef {name} : rawptr;" for name in self.funcpointers]

        section("enums and flags")
        for name, kind, entries in self.enum_decls:
            if not entries:  # flags with nothing defined yet
                out.append(f"typedef {name} : {kind};")
                continue
            out.append(f"enum {name} : {kind}\n{{")
            out += [f"    {k} = {v if v < 0 or kind[0] == 'i' else hex(v)}," for k, v in entries.items()]
            out.append("};")

        section("structs and unions")
        for category, name, fields in self.structs:
            out.append(f"{category} {name}\n{{")
            out += [f"    {kind} {ref}{field}{' = ' + default if default else ''};" for kind, ref, field, default, _ in fields]
            out.append("};")

        for title, direct in (("functions", True), ("extension functions (need vulkan_ext.c)", False)):
            section(title)
            for ret, name, params, extension in self.functions:
                if self.is_direct(extension) == direct:
                    text = f"extern {ret} {name}(" + ", ".join(f"{k}\0{r}{n}" for k, r, n, _, _ in params) + ");"
                    lines = textwrap.wrap(text, 118, subsequent_indent="    ", break_long_words=False)
                    out += [line.replace("\0", " ") for line in lines]  # (a type and its name stay on one line)
        out.append(textwrap.dedent("""\

            // Finds the functions above for this instance. Call it once, after vkCreateInstance and before using any of them.
            // Calling one whose extension isn't enabled crashes.
            extern void vk_load_extensions(VkInstance instance);

            // Has handler called with each message from the validation layers (VK_EXT_debug_utils): the messages chosen in info,
            // whose callback fields are filled in here. handler must stay where it is until vkDestroyDebugUtilsMessengerEXT, and
            // can be called from any thread that's making a Vulkan call. text is a C string.
            function void VkMessageHandler(VkDebugUtilsMessageSeverityFlagsEXT severity, rawptr text);
            extern VkResult vk_create_messenger(VkInstance instance, VkDebugUtilsMessengerCreateInfoEXT &info,
                VkMessageHandler &handler, VkDebugUtilsMessengerEXT &messenger);"""))
        return "\n".join(out) + "\n"

    def constant_uses(self):
        for f in self.root.findall("feature"):
            if for_vulkan(f) and tuple(int(n) for n in f.get("number").split(".")) <= API:
                yield from (e for e in f.findall("require/enum") if not e.get("extends"))

    @staticmethod
    def is_direct(extension):
        return extension is None or extension in LOADER_EXPORTS

    def c_type(self, kind, ref):
        if ref or kind == "rawptr":
            return "void*"
        if kind in C_TYPE:
            return C_TYPE[kind]
        for name, k in self.handles:
            if name == kind:
                return "void*" if k == "rawptr" else C_TYPE[k]
        for name, k, _ in self.enum_decls:
            if name == kind:
                return C_TYPE[k]
        sys.exit(f"vkgen: {kind} can't be passed by value through vulkan_ext.c")

    def write_c(self):
        out = [textwrap.dedent("""\
            /* vulkan_ext.c: the Vulkan extension functions the loader library doesn't export, for lib/vulkan.vc.
             * Generated by tools/vkgen/vkgen.py. Don't edit it: change the generator and run it again.
             * Add this file to vizcomp's command line. It needs no Vulkan headers and no C runtime. */
            #if defined(_WIN32) && !defined(_WIN64)
            #define VKAPI __stdcall
            #else
            #define VKAPI
            #endif
            #if defined(_WIN32)
            #define VKIMPORT __declspec(dllimport)
            #else
            #define VKIMPORT
            #endif

            typedef void (VKAPI *vk_fn)(void);
            VKIMPORT vk_fn VKAPI vkGetInstanceProcAddr(void* instance, const char* name);
            """)]
        loads = []
        for ret, name, params, extension in self.functions:
            if self.is_direct(extension):
                continue
            types = [self.c_type(k, r) for k, r, _, _, _ in params]
            args = ", ".join(f"{t} {p[4]}" for t, p in zip(types, params))
            r = self.c_type(ret, "")
            out.append(f"static {r} (VKAPI *p_{name})({', '.join(types)});")
            out.append(f"{r} {name}({args}) {{ {'' if r == 'void' else 'return '}p_{name}({', '.join(p[4] for p in params)}); }}")
            loads.append(f'    *(vk_fn*)&p_{name} = vkGetInstanceProcAddr(instance, "{name}");')
        out.append("\nvoid vk_load_extensions(void* instance) {\n" + "\n".join(loads) + "\n}")
        out.append(textwrap.dedent("""\

            /* A VIZC function value (see "function values" in runtime/vizrt.c). */
            typedef struct {
                unsigned char data[16];
                void (*destroy)(void* captures);
                void (*action)(void* captures, unsigned severity, const char* text);
            } message_handler;

            typedef struct {
                int sType;
                const void* pNext;
                unsigned flags;
                const char* pMessageIdName;
                int messageIdNumber;
                const char* pMessage;
            } callback_data; /* the start of VkDebugUtilsMessengerCallbackDataEXT */

            typedef struct {
                int sType;
                const void* pNext;
                unsigned flags, messageSeverity, messageType;
                unsigned (VKAPI *pfnUserCallback)(unsigned, unsigned, const callback_data*, void*);
                void* pUserData;
            } messenger_info; /* VkDebugUtilsMessengerCreateInfoEXT */

            static unsigned VKAPI on_message(unsigned severity, unsigned types, const callback_data* data, void* user) {
                message_handler* h = (message_handler*)user;
                void* captures = h->data[15] == 0xff ? (void*)h->data : *(void**)h->data;
                (void)types;
                h->action(captures, severity, data->pMessage ? data->pMessage : "");
                return 0; /* VK_FALSE: let the call that caused it go ahead */
            }

            int vk_create_messenger(void* instance, messenger_info* info, message_handler* handler, unsigned long long* messenger) {
                info->pfnUserCallback = on_message;
                info->pUserData = handler;
                return vkCreateDebugUtilsMessengerEXT(instance, info, 0, messenger);
            }"""))
        return "\n".join(out) + "\n"

    def write_check(self):
        """A C program: compiling it checks the enums and constants, and it prints the structs as vulkan_layout.vc does."""
        out = ["#include <stddef.h>\n#include <stdio.h>\n#include <vulkan/vulkan.h>"]
        for _, kind, entries in self.enum_decls:
            out += [f'_Static_assert({k} == {v}{"ULL" if kind == "u64" else ""}, "{k}");' for k, v in entries.items()]
        for name in self.used_constants:
            kind, value = self.constant(name)
            out.append(f'_Static_assert({name} == {value}{"f" if kind == "f32" else "ULL" if kind == "u64" else "u"}, "{name}");')
        out.append("int main(void) {")
        for _, name, fields in self.structs:
            out.append(f'    printf("{name} %d:", (int)sizeof({name}));')
            out += [f'    printf(" {f} %d", (int)offsetof({name}, {c}));' for _, _, f, _, c in fields]
            out.append('    printf("\\n");')
        out.append("    return 0;\n}")
        return "\n".join(out) + "\n"


def main():
    ap = argparse.ArgumentParser(description="Generates VIZC's Vulkan bindings from vk.xml.")
    ap.add_argument("registry", nargs="?", help="vk.xml (default: the one in $VULKAN_SDK)")
    ap.add_argument("--out", default=os.path.join(os.path.dirname(__file__), "..", "..", "lib"), help="folder to write to")
    ap.add_argument("--check", metavar="FILE", help="also write a C program that checks the bindings")
    args = ap.parse_args()
    if not args.registry:
        if not os.environ.get("VULKAN_SDK"):
            sys.exit("vkgen: VULKAN_SDK isn't set; give the path of vk.xml")
        args.registry = os.path.join(os.environ["VULKAN_SDK"], "share", "vulkan", "registry", "vk.xml")
    g = Generator(args.registry)
    g.collect()
    files = [(os.path.join(args.out, "vulkan.vc"), g.write_vizc()), (os.path.join(args.out, "vulkan_ext.c"), g.write_c())]
    if args.check:
        files.append((args.check, g.write_check()))
    for path, text in files:
        with open(path, "w", encoding="utf-8", newline="\n") as f:
            f.write(text)
    print(f"{len(g.functions)} functions, {len(g.structs)} structs and unions, {len(g.enum_decls)} enums, {len(g.handles)} handles")


main()
