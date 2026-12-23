#define _GNU_SOURCE
#include <ctype.h>
#include <stdbool.h>
#include <string.h>

#include "highlight.h"

enum kind {
	K_CODE,
	K_MARKUP,
	K_MARKDOWN,
	K_DIFF,
	K_CONF,
};

/* What is open at the end of a line. For code: 0 nothing, 1 a block comment,
 * 2 and 3 the first and second kind of multi-line string; markup: 4 a tag;
 * markdown: 5 a fenced block. */
enum {
	S_NONE = 0,
	S_BLOCK = 1,
	S_MULTI = 2,
	S_TAG = 4,
	S_FENCE = 5,
};

struct lang {
	const char *name;
	const char *files;        /* names and extensions, lower case, space separated */
	const char *shebang;      /* interpreters, space separated */
	enum kind kind;
	const char *line_comment; /* up to two, space separated: "// #" */
	const char *block_open, *block_close;
	const char *multi_open[2], *multi_close[2]; /* strings that run over lines */
	bool multi_escape;        /* a backslash in them escapes */
	const char *quotes;       /* characters that begin a one-line string */
	char preproc;             /* a line that begins with it is a directive */
	char annot;               /* "@name" is an annotation or an at-rule */
	bool dollar;              /* "$name", "${...}" and "$(...)" are variables */
	bool dash_idents;         /* a name may contain "-" */
	bool hash_colour;         /* "#fff" is a number */
	bool string_key;          /* a string followed by ":" is a key (JSON) */
	bool ident_key;           /* a name followed by ":" is a key (CSS) */
	bool caps_const;          /* NAMES IN CAPITALS are constants */
	const char *keywords, *types, *constants;
};

/* --- The languages ------------------------------------------------------------------ */

static const struct lang langs[] = {
	{.name = "C", .files = "c h", .kind = K_CODE, .line_comment = "//", .block_open = "/*",
		.block_close = "*/", .quotes = "\"'", .preproc = '#', .caps_const = true,
		.keywords = "auto break case const continue default do else enum extern for goto if inline "
			"register restrict return sizeof static struct switch typedef union volatile while "
			"_Alignas _Alignof _Atomic _Bool _Generic _Noreturn _Static_assert _Thread_local alignas "
			"alignof bool constexpr false nullptr static_assert thread_local true typeof",
		.types = "void char short int long float double signed unsigned size_t ssize_t ptrdiff_t "
			"intptr_t uintptr_t int8_t int16_t int32_t int64_t uint8_t uint16_t uint32_t uint64_t "
			"off_t FILE va_list",
		.constants = "NULL EOF"},
	{.name = "C++", .files = "cc cpp cxx cppm hpp hh hxx ino cu", .kind = K_CODE, .line_comment = "//",
		.block_open = "/*", .block_close = "*/", .quotes = "\"'", .preproc = '#', .caps_const = true,
		.keywords = "alignas alignof and auto break case catch class const consteval constexpr "
			"constinit continue decltype default delete do dynamic_cast else enum explicit export "
			"extern false final for friend goto if import inline module mutable namespace new noexcept not nullptr "
			"operator or override private protected public register reinterpret_cast return sizeof "
			"static static_assert static_cast struct switch template this thread_local throw true try "
			"typedef typeid typename union using virtual volatile while concept requires co_await "
			"co_return co_yield",
		.types = "void bool char short int long float double signed unsigned size_t string vector map "
			"set array unique_ptr shared_ptr int8_t int16_t int32_t int64_t uint8_t uint16_t uint32_t "
			"uint64_t",
		.constants = "NULL nullptr"},
	{.name = "Python", .files = "py pyw pyi", .shebang = "python python3", .kind = K_CODE,
		.line_comment = "#", .multi_open = {"\"\"\"", "'''"}, .multi_close = {"\"\"\"", "'''"},
		.multi_escape = true, .quotes = "\"'", .annot = '@', .caps_const = true,
		.keywords = "and as assert async await break class continue def del elif else except finally "
			"for from global if import in is lambda nonlocal not or pass raise return try while with "
			"yield match case",
		.types = "int str float bool list dict set tuple bytes object type range len print self cls "
			"frozenset complex",
		.constants = "True False None"},
	{.name = "GDScript", .files = "gd", .kind = K_CODE, .line_comment = "#",
		.multi_open = {"\"\"\"", "'''"}, .multi_close = {"\"\"\"", "'''"}, .multi_escape = true,
		.quotes = "\"'", .annot = '@', .caps_const = true,
		.keywords = "and as assert await break breakpoint class class_name const continue elif else enum "
			"extends for func if in is match not or pass preload return signal static super var void "
			"while yield when",
		.types = "int float bool String Vector2 Vector2i Vector3 Vector3i Vector4 Color Array Dictionary "
			"Node Node2D Node3D Control Resource Transform2D Transform3D Basis Quaternion Rect2 "
			"StringName NodePath Object RefCounted Callable Signal PackedScene Variant",
		.constants = "true false null PI TAU INF NAN self"},
	{.name = "Lua", .files = "lua", .shebang = "lua luajit", .kind = K_CODE, .line_comment = "--",
		.block_open = "--[[", .block_close = "]]", .multi_open = {"[["}, .multi_close = {"]]"},
		.quotes = "\"'",
		.keywords = "and break do else elseif end for function goto if in local not or repeat return "
			"then until while",
		.types = "string table math io os coroutine debug utf8 require print pairs ipairs",
		.constants = "true false nil self _G _ENV"},
	{.name = "Rust", .files = "rs", .kind = K_CODE, .line_comment = "//", .block_open = "/*",
		.block_close = "*/", .quotes = "\"", .caps_const = true,
		.keywords = "as async await break const continue crate dyn else enum extern fn for if impl in "
			"let loop match mod move mut pub ref return self Self static struct super trait type unsafe "
			"use where while macro_rules",
		.types = "i8 i16 i32 i64 i128 isize u8 u16 u32 u64 u128 usize f32 f64 bool char str String Vec "
			"Option Result Box Rc Arc HashMap",
		.constants = "true false None Some Ok Err"},
	{.name = "Go", .files = "go", .kind = K_CODE, .line_comment = "//", .block_open = "/*",
		.block_close = "*/", .multi_open = {"`"}, .multi_close = {"`"}, .quotes = "\"'",
		.keywords = "break case chan const continue default defer else fallthrough for func go goto if "
			"import interface map package range return select struct switch type var",
		.types = "bool byte rune string int int8 int16 int32 int64 uint uint8 uint16 uint32 uint64 "
			"uintptr float32 float64 complex64 complex128 error any",
		.constants = "true false nil iota"},
	{.name = "JavaScript", .files = "js mjs cjs jsx ts tsx", .shebang = "node deno bun", .kind = K_CODE,
		.line_comment = "//", .block_open = "/*", .block_close = "*/", .multi_open = {"`"},
		.multi_close = {"`"}, .multi_escape = true, .quotes = "\"'",
		.keywords = "abstract as async await break case catch class const continue debugger declare "
			"default delete do else enum export extends finally for from function if implements import "
			"in instanceof interface let namespace new of package private protected public readonly "
			"return static super switch this throw try type typeof var void while with yield",
		.types = "string number boolean any unknown never object symbol bigint Array Object Promise Map "
			"Set Date Error",
		.constants = "true false null undefined NaN Infinity"},
	{.name = "JSON", .files = "json jsonc json5 geojson gltf", .kind = K_CODE, .quotes = "\"",
		.string_key = true, .constants = "true false null"},
	{.name = "Shell", .files = "sh bash zsh fish ksh bashrc zshrc profile", .shebang = "sh bash zsh dash ksh fish",
		.kind = K_CODE, .line_comment = "#", .quotes = "\"'`", .dollar = true,
		.keywords = "if then else elif fi for while until do done case esac in function select time "
			"return exit break continue local export readonly declare unset shift source alias set trap "
			"eval exec",
		.types = "echo cd ls cat grep sed awk read printf test mkdir rm cp mv",
		.constants = "true false"},
	{.name = "GLSL", .files = "glsl vert frag comp geom tesc tese gdshader shader wgsl", .kind = K_CODE,
		.line_comment = "//", .block_open = "/*", .block_close = "*/", .quotes = "\"", .preproc = '#',
		.keywords = "attribute break const continue discard do else for if in inout layout out "
			"precision return struct switch uniform varying while case default flat smooth centroid "
			"highp mediump lowp shader_type render_mode",
		.types = "void bool int uint float double vec2 vec3 vec4 ivec2 ivec3 ivec4 uvec2 uvec3 uvec4 "
			"bvec2 bvec3 bvec4 mat2 mat3 mat4 sampler2D sampler3D samplerCube sampler2DArray",
		.constants = "true false gl_Position gl_FragColor gl_FragCoord"},
	{.name = "Meson", .files = "meson.build meson.options meson_options.txt", .kind = K_CODE,
		.line_comment = "#", .multi_open = {"'''"}, .multi_close = {"'''"}, .quotes = "'",
		.keywords = "if elif else endif foreach endforeach and or not break continue",
		.types = "project executable library shared_library static_library dependency declare_dependency "
			"custom_target files include_directories configure_file install_data subdir find_program "
			"get_option import run_command test",
		.constants = "true false"},
	{.name = "Makefile", .files = "makefile gnumakefile mk", .kind = K_CODE, .line_comment = "#",
		.quotes = "\"'", .dollar = true,
		.keywords = "ifeq ifneq ifdef ifndef else endif include define endef export override",
		.types = "", .constants = ""},
	{.name = "CMake", .files = "cmakelists.txt cmake", .kind = K_CODE, .line_comment = "#",
		.quotes = "\"", .dollar = true,
		.keywords = "if elseif else endif foreach endforeach while endwhile function endfunction macro "
			"endmacro return set include option",
		.types = "project add_executable add_library target_link_libraries find_package "
			"target_include_directories install",
		.constants = "ON OFF TRUE FALSE"},
	{.name = "CSS", .files = "css scss less", .kind = K_CODE, .line_comment = "//", .block_open = "/*",
		.block_close = "*/", .quotes = "\"'", .annot = '@', .dash_idents = true, .hash_colour = true,
		.ident_key = true, .keywords = "important", .constants = "none auto inherit initial"},
	{.name = "HTML", .files = "html htm xhtml xml svg xsl plist ui qrc xspf", .kind = K_MARKUP},
	{.name = "Markdown", .files = "md markdown mdown", .kind = K_MARKDOWN},
	{.name = "Diff", .files = "diff patch", .kind = K_DIFF},
	{.name = "Config", .files = "toml yaml yml ini cfg conf desktop properties service timer rules "
		"tscn tres import godot gitconfig editorconfig theme", .kind = K_CONF},
};

/* --- Finding one ------------------------------------------------------------------------ */

/* Is `word` of `length` bytes in the space-separated list? */
static bool in_list(const char *list, const char *word, size_t length) {
	if (list == NULL) {
		return false;
	}
	for (const char *at = list; *at != '\0';) {
		while (*at == ' ') {
			at++;
		}
		const char *end = strchr(at, ' ');
		size_t size = end != NULL ? (size_t)(end - at) : strlen(at);
		if (size == length && memcmp(at, word, length) == 0) {
			return true;
		}
		at += size;
	}
	return false;
}

const struct lang *lang_find(const char *name, const char *head, size_t head_length) {
	const char *base = strrchr(name, '/');
	base = base != NULL ? base + 1 : name;
	char lower[256];
	size_t length = strlen(base);
	if (length >= sizeof(lower)) {
		length = sizeof(lower) - 1;
	}
	for (size_t i = 0; i < length; i++) {
		lower[i] = (char)tolower((unsigned char)base[i]);
	}
	lower[length] = '\0';
	const char *dot = strrchr(lower, '.');
	for (size_t i = 0; i < sizeof(langs) / sizeof(langs[0]); i++) {
		if (in_list(langs[i].files, lower, length) ||
				(dot != NULL && dot != lower && in_list(langs[i].files, dot + 1, strlen(dot + 1))) ||
				(lower[0] == '.' && in_list(langs[i].files, lower + 1, length - 1))) {
			return &langs[i];
		}
	}
	/* A "#!" line names the interpreter, perhaps after env. */
	if (head_length > 2 && head[0] == '#' && head[1] == '!') {
		const char *end = memchr(head, '\n', head_length);
		size_t line = end != NULL ? (size_t)(end - head) : head_length;
		for (size_t i = 0; i < sizeof(langs) / sizeof(langs[0]); i++) {
			if (langs[i].shebang == NULL) {
				continue;
			}
			for (size_t at = 2; at < line; at++) {
				if (head[at] == '/' || head[at] == ' ') {
					size_t start = at + 1, stop = start;
					while (stop < line && head[stop] != ' ' && head[stop] != '/' && head[stop] != '\r') {
						stop++;
					}
					/* "python3.11" is "python3". */
					size_t word = stop - start;
					for (size_t trim = word; trim > 0; trim--) {
						if (in_list(langs[i].shebang, head + start, trim) && (trim == word ||
								head[start + trim] == '.' || isdigit((unsigned char)head[start + trim]))) {
							return &langs[i];
						}
					}
				}
			}
		}
	}
	return NULL;
}

const char *lang_name(const struct lang *lang) {
	return lang != NULL ? lang->name : "Plain text";
}

/* --- Tokenizing ------------------------------------------------------------------------------ */

static void paint(uint8_t *classes, size_t from, size_t to, enum token_class class) {
	if (classes != NULL) {
		memset(classes + from, class, to - from);
	}
}

static bool starts(const char *s, size_t n, const char *prefix) {
	size_t length = strlen(prefix);
	return length > 0 && n >= length && memcmp(s, prefix, length) == 0;
}

/* Where `needle` first is in s[from..n), or n if it is not. */
static size_t find(const char *s, size_t n, size_t from, const char *needle, bool escape) {
	size_t length = strlen(needle);
	for (size_t i = from; i + length <= n; i++) {
		if (escape && s[i] == '\\') {
			i++;
			continue;
		}
		if (memcmp(s + i, needle, length) == 0) {
			return i;
		}
	}
	return n;
}

static bool ident_start(const struct lang *lang, char c) {
	return isalpha((unsigned char)c) || c == '_' || (lang->dash_idents && c == '-') ||
		((unsigned char)c >= 0x80);
}

static bool ident_char(const struct lang *lang, char c) {
	return isalnum((unsigned char)c) || c == '_' || (lang->dash_idents && c == '-') ||
		((unsigned char)c >= 0x80);
}

/* Code in any of the C-like languages. `state` is what is open from the line
 * before. */
static uint8_t code_line(const struct lang *lang, uint8_t state, const char *s, size_t n, uint8_t *cls) {
	size_t i = 0;
	paint(cls, 0, n, C_NORMAL);
	if (state == S_BLOCK && lang->block_close != NULL) {
		size_t end = find(s, n, 0, lang->block_close, false);
		if (end == n) {
			paint(cls, 0, n, C_COMMENT);
			return S_BLOCK;
		}
		i = end + strlen(lang->block_close);
		paint(cls, 0, i, C_COMMENT);
	} else if (state >= S_MULTI && state < S_MULTI + 2 && lang->multi_close[state - S_MULTI] != NULL) {
		const char *close = lang->multi_close[state - S_MULTI];
		size_t end = find(s, n, 0, close, lang->multi_escape);
		if (end == n) {
			paint(cls, 0, n, C_STRING);
			return state;
		}
		i = end + strlen(close);
		paint(cls, 0, i, C_STRING);
	}
	/* A directive at the start of a line: "#include <x.h>", "#define". */
	if (lang->preproc != '\0') {
		size_t at = i;
		while (at < n && (s[at] == ' ' || s[at] == '\t')) {
			at++;
		}
		if (at < n && s[at] == lang->preproc && i == 0) {
			size_t end = at + 1;
			while (end < n && (s[end] == ' ' || s[end] == '\t')) {
				end++;
			}
			while (end < n && (isalnum((unsigned char)s[end]) || s[end] == '_')) {
				end++;
			}
			paint(cls, at, end, C_PREPROC);
			size_t word = at + 1;
			while (word < end && (s[word] == ' ' || s[word] == '\t')) {
				word++;
			}
			if (end - word == 7 && memcmp(s + word, "include", 7) == 0) {
				size_t arg = end;
				while (arg < n && s[arg] == ' ') {
					arg++;
				}
				if (arg < n && s[arg] == '<') {
					size_t close = find(s, n, arg, ">", false);
					paint(cls, arg, close < n ? close + 1 : n, C_STRING);
					end = close < n ? close + 1 : n;
				}
			}
			i = end;
		}
	}
	while (i < n) {
		char c = s[i];
		if (c == ' ' || c == '\t') {
			i++;
			continue;
		}
		if (lang->block_open != NULL && starts(s + i, n - i, lang->block_open)) {
			size_t from = i + strlen(lang->block_open);
			size_t end = find(s, n, from, lang->block_close, false);
			if (end == n) {
				paint(cls, i, n, C_COMMENT);
				return S_BLOCK;
			}
			end += strlen(lang->block_close);
			paint(cls, i, end, C_COMMENT);
			i = end;
			continue;
		}
		if (lang->line_comment != NULL) {
			const char *comment = lang->line_comment;
			bool is_comment = false;
			while (*comment != '\0' && !is_comment) {
				const char *end = strchr(comment, ' ');
				size_t size = end != NULL ? (size_t)(end - comment) : strlen(comment);
				if (size > 0 && n - i >= size && memcmp(s + i, comment, size) == 0) {
					is_comment = true;
				}
				comment += size;
				while (*comment == ' ') {
					comment++;
				}
			}
			if (is_comment) {
				paint(cls, i, n, C_COMMENT);
				return S_NONE;
			}
		}
		bool opened = false;
		for (int m = 0; m < 2 && lang->multi_open[m] != NULL && !opened; m++) {
			if (starts(s + i, n - i, lang->multi_open[m])) {
				size_t from = i + strlen(lang->multi_open[m]);
				size_t end = find(s, n, from, lang->multi_close[m], lang->multi_escape);
				if (end == n) {
					paint(cls, i, n, C_STRING);
					return (uint8_t)(S_MULTI + m);
				}
				end += strlen(lang->multi_close[m]);
				paint(cls, i, end, C_STRING);
				i = end;
				opened = true;
			}
		}
		if (opened) {
			continue;
		}
		if (lang->quotes != NULL && c != '\0' && strchr(lang->quotes, c) != NULL) {
			size_t end = i + 1;
			while (end < n && s[end] != c) {
				end += s[end] == '\\' && end + 1 < n ? 2 : 1;
			}
			end = end < n ? end + 1 : n;
			bool key = false;
			if (lang->string_key) {
				size_t after = end;
				while (after < n && (s[after] == ' ' || s[after] == '\t')) {
					after++;
				}
				key = after < n && s[after] == ':';
			}
			paint(cls, i, end, key ? C_KEY : C_STRING);
			i = end;
			continue;
		}
		if (lang->dollar && c == '$' && i + 1 < n) {
			size_t end = i + 1;
			if (s[end] == '(' || s[end] == '{') {
				char close = s[end] == '(' ? ')' : '}';
				while (end < n && s[end] != close) {
					end++;
				}
				end = end < n ? end + 1 : n;
			} else if (isalpha((unsigned char)s[end]) || s[end] == '_') {
				while (end < n && (isalnum((unsigned char)s[end]) || s[end] == '_')) {
					end++;
				}
			} else {
				end++;
			}
			paint(cls, i, end, C_CONSTANT);
			i = end;
			continue;
		}
		if (lang->annot != '\0' && c == lang->annot && i + 1 < n && isalpha((unsigned char)s[i + 1])) {
			size_t end = i + 1;
			while (end < n && ident_char(lang, s[end])) {
				end++;
			}
			paint(cls, i, end, C_PREPROC);
			i = end;
			continue;
		}
		if (lang->hash_colour && c == '#' && i + 1 < n && isxdigit((unsigned char)s[i + 1])) {
			size_t end = i + 1;
			while (end < n && isxdigit((unsigned char)s[end])) {
				end++;
			}
			paint(cls, i, end, C_NUMBER);
			i = end;
			continue;
		}
		bool after_ident = i > 0 && ident_char(lang, s[i - 1]);
		if ((isdigit((unsigned char)c) || (c == '.' && i + 1 < n && isdigit((unsigned char)s[i + 1]))) &&
				!after_ident) {
			size_t end = i + 1;
			while (end < n && (isalnum((unsigned char)s[end]) || s[end] == '_' ||
					(s[end] == '.' && end + 1 < n && isdigit((unsigned char)s[end + 1])))) {
				end++;
			}
			paint(cls, i, end, C_NUMBER);
			i = end;
			continue;
		}
		if (ident_start(lang, c) && !after_ident) {
			size_t end = i + 1;
			while (end < n && ident_char(lang, s[end])) {
				end++;
			}
			size_t length = end - i;
			enum token_class class = C_NORMAL;
			if (in_list(lang->keywords, s + i, length)) {
				class = C_KEYWORD;
			} else if (in_list(lang->types, s + i, length)) {
				class = C_TYPE;
			} else if (in_list(lang->constants, s + i, length)) {
				class = C_CONSTANT;
			} else {
				size_t after = end;
				while (after < n && s[after] == ' ') {
					after++;
				}
				if (lang->ident_key && after < n && s[after] == ':') {
					class = C_KEY;
				} else if (end < n && s[end] == '(') {
					class = C_FUNCTION;
				} else if (lang->caps_const && length >= 2) {
					bool caps = true;
					for (size_t k = i; k < end; k++) {
						caps = caps && (isupper((unsigned char)s[k]) || isdigit((unsigned char)s[k]) || s[k] == '_');
					}
					class = caps ? C_CONSTANT : C_NORMAL;
				}
			}
			paint(cls, i, end, class);
			i = end;
			continue;
		}
		/* Operators: Monokai has them pink. A "<" of an include and a "-" in a name are not reached. */
		if (strchr("+-*/%=<>!&|^~?:", c) != NULL && !lang->dash_idents && !lang->string_key) {
			paint(cls, i, i + 1, C_OPERATOR);
		}
		i++;
	}
	return S_NONE;
}

/* HTML and XML: comments, tags with their attributes, entities. */
static uint8_t markup_line(uint8_t state, const char *s, size_t n, uint8_t *cls) {
	size_t i = 0;
	paint(cls, 0, n, C_NORMAL);
	while (i < n) {
		if (state == S_BLOCK) {
			size_t end = find(s, n, i, "-->", false);
			if (end == n) {
				paint(cls, i, n, C_COMMENT);
				return S_BLOCK;
			}
			paint(cls, i, end + 3, C_COMMENT);
			i = end + 3;
			state = S_NONE;
			continue;
		}
		if (state == S_TAG) {
			char c = s[i];
			if (c == '>') {
				paint(cls, i, i + 1, C_KEYWORD);
				state = S_NONE;
				i++;
			} else if (c == '"' || c == '\'') {
				size_t end = i + 1;
				while (end < n && s[end] != c) {
					end++;
				}
				end = end < n ? end + 1 : n;
				paint(cls, i, end, C_STRING);
				i = end;
			} else if (isalpha((unsigned char)c) || c == '_' || c == ':') {
				size_t end = i + 1;
				while (end < n && (isalnum((unsigned char)s[end]) || s[end] == '_' || s[end] == '-' ||
						s[end] == ':' || s[end] == '.')) {
					end++;
				}
				paint(cls, i, end, C_TYPE);
				i = end;
			} else {
				i++;
			}
			continue;
		}
		if (starts(s + i, n - i, "<!--")) {
			state = S_BLOCK;
			paint(cls, i, i + 4, C_COMMENT);
			i += 4;
			continue;
		}
		if (s[i] == '<' && i + 1 < n && (isalpha((unsigned char)s[i + 1]) || s[i + 1] == '/' ||
				s[i + 1] == '!' || s[i + 1] == '?')) {
			size_t end = i + 1;
			while (end < n && (isalnum((unsigned char)s[end]) || strchr("/!?:-_.", s[end]) != NULL)) {
				end++;
			}
			paint(cls, i, end, C_KEYWORD);
			state = S_TAG;
			i = end;
			continue;
		}
		if (s[i] == '&') {
			size_t end = i + 1;
			while (end < n && end - i < 10 && s[end] != ';' && !isspace((unsigned char)s[end])) {
				end++;
			}
			if (end < n && s[end] == ';') {
				paint(cls, i, end + 1, C_CONSTANT);
				i = end + 1;
				continue;
			}
		}
		i++;
	}
	return state;
}

/* Inline Markdown in a stretch of a line. */
static void markdown_inline(const char *s, size_t n, uint8_t *cls) {
	bool links = true; /* there may be more of them */
	for (size_t i = 0; i < n;) {
		char c = s[i];
		if (c == '`') {
			size_t end = find(s, n, i + 1, "`", false);
			if (end < n) {
				paint(cls, i, end + 1, C_STRING);
				i = end + 1;
				continue;
			}
		} else if (c == '*' || c == '_') {
			size_t mark = i + 1 < n && s[i + 1] == c ? 2 : 1;
			char pattern[3] = {c, mark == 2 ? c : '\0', '\0'};
			if (i + mark < n && !isspace((unsigned char)s[i + mark]) && (c == '*' || i == 0 ||
					!isalnum((unsigned char)s[i - 1]))) {
				size_t end = find(s, n, i + mark, pattern, false);
				if (end < n && end > i + mark) {
					paint(cls, i, end + mark, C_EMPHASIS);
					i = end + mark;
					continue;
				}
			}
		} else if (c == '[' && links) {
			size_t close = find(s, n, i + 1, "](", false);
			links = close < n; /* none after this one, then: not looked for again */
			if (close < n) {
				size_t end = find(s, n, close + 2, ")", false);
				links = end < n;
				if (end < n) {
					paint(cls, i, close + 1, C_FUNCTION);
					paint(cls, close + 1, end + 1, C_COMMENT);
					i = end + 1;
					continue;
				}
			}
		}
		i++;
	}
}

static uint8_t markdown_line(uint8_t state, const char *s, size_t n, uint8_t *cls) {
	paint(cls, 0, n, C_NORMAL);
	size_t at = 0;
	while (at < n && at < 3 && s[at] == ' ') {
		at++;
	}
	bool fence = starts(s + at, n - at, "```") || starts(s + at, n - at, "~~~");
	if (state == S_FENCE) {
		paint(cls, 0, n, C_STRING);
		return fence ? S_NONE : S_FENCE;
	}
	if (fence) {
		paint(cls, 0, n, C_STRING);
		return S_FENCE;
	}
	size_t hashes = 0;
	while (at + hashes < n && s[at + hashes] == '#') {
		hashes++;
	}
	if (hashes > 0 && hashes <= 6 && (at + hashes == n || s[at + hashes] == ' ')) {
		paint(cls, 0, n, C_HEADING);
		return S_NONE;
	}
	if (at < n && s[at] == '>') {
		paint(cls, 0, n, C_COMMENT);
		return S_NONE;
	}
	size_t rule = at;
	while (rule < n && (s[rule] == '-' || s[rule] == '*' || s[rule] == '_' || s[rule] == ' ')) {
		rule++;
	}
	if (rule == n && n - at >= 3 && s[at] != ' ') {
		paint(cls, 0, n, C_COMMENT);
		return S_NONE;
	}
	/* A list marker. */
	size_t from = at;
	if (at + 1 < n && (s[at] == '-' || s[at] == '*' || s[at] == '+') && s[at + 1] == ' ') {
		paint(cls, at, at + 1, C_KEYWORD);
		from = at + 2;
	} else {
		size_t digits = at;
		while (digits < n && isdigit((unsigned char)s[digits])) {
			digits++;
		}
		if (digits > at && digits + 1 < n && s[digits] == '.' && s[digits + 1] == ' ') {
			paint(cls, at, digits + 1, C_KEYWORD);
			from = digits + 2;
		}
	}
	markdown_inline(s + from, n - from, cls != NULL ? cls + from : NULL);
	return S_NONE;
}

static uint8_t diff_line(const char *s, size_t n, uint8_t *cls) {
	enum token_class class = C_NORMAL;
	if (starts(s, n, "+++") || starts(s, n, "---") || starts(s, n, "diff ") || starts(s, n, "index ")) {
		class = C_HEADING;
	} else if (n > 0 && s[0] == '@') {
		class = C_KEYWORD;
	} else if (n > 0 && s[0] == '+') {
		class = C_ADDED;
	} else if (n > 0 && s[0] == '-') {
		class = C_REMOVED;
	}
	paint(cls, 0, n, class);
	return S_NONE;
}

/* Settings files: sections, keys and values. */
static uint8_t conf_line(const char *s, size_t n, uint8_t *cls) {
	static const struct lang value = {.kind = K_CODE, .quotes = "\"'", .line_comment = "#",
		.constants = "true false null yes no on off True False None"};
	paint(cls, 0, n, C_NORMAL);
	size_t at = 0;
	while (at < n && (s[at] == ' ' || s[at] == '\t')) {
		at++;
	}
	if (at == n) {
		return S_NONE;
	}
	if (s[at] == '#' || s[at] == ';') {
		paint(cls, at, n, C_COMMENT);
		return S_NONE;
	}
	if (s[at] == '[') {
		paint(cls, at, n, C_HEADING);
		return S_NONE;
	}
	if (starts(s + at, n - at, "---") || starts(s + at, n - at, "...")) {
		paint(cls, at, n, C_HEADING);
		return S_NONE;
	}
	if (s[at] == '-' && at + 1 < n && s[at + 1] == ' ') {
		paint(cls, at, at + 1, C_KEYWORD);
		at += 2;
	}
	/* A key runs to a ":" followed by a space or the end, or to an "=". */
	size_t key_end = at;
	bool found = false;
	for (; key_end < n; key_end++) {
		char c = s[key_end];
		if (c == '=' || (c == ':' && (key_end + 1 == n || s[key_end + 1] == ' '))) {
			found = true;
			break;
		}
		if (c == '"' || c == '\'') {
			if (key_end > at) {
				break; /* a quote in the middle is part of a value, not a key */
			}
			size_t end = key_end + 1;
			while (end < n && s[end] != c) {
				end++;
			}
			key_end = end;
			continue;
		}
		if (c == '#' || c == '{' || c == '[') {
			break;
		}
	}
	size_t value_from = at;
	if (found && key_end < n) {
		size_t end = key_end;
		while (end > at && (s[end - 1] == ' ' || s[end - 1] == '\t')) {
			end--;
		}
		paint(cls, at, end, C_KEY);
		value_from = key_end + 1;
	}
	code_line(&value, S_NONE, s + value_from, n - value_from, cls != NULL ? cls + value_from : NULL);
	return S_NONE;
}

uint8_t lang_line(const struct lang *lang, uint8_t state, const char *line, size_t length, uint8_t *classes) {
	if (lang == NULL) {
		paint(classes, 0, length, C_NORMAL);
		return S_NONE;
	}
	switch (lang->kind) {
	case K_CODE:
		return code_line(lang, state, line, length, classes);
	case K_MARKUP:
		return markup_line(state, line, length, classes);
	case K_MARKDOWN:
		return markdown_line(state, line, length, classes);
	case K_DIFF:
		return diff_line(line, length, classes);
	case K_CONF:
		return conf_line(line, length, classes);
	}
	return S_NONE;
}
