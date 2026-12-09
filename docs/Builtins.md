# Built-in Functions and Variables

The MiLa builtin functions.<br>
These collection of MiLa functions are always present
and doesnt require you to run an external file.

* [Text IO](#io-text)
* [File IO](#io-file)
* [File Operations](#file-ops)
* [Lists](#list)
* [Dictionaries](#dict)
* [Functional Stuff](#func)
* [Sorting](#sort)
* [Environments](#env)
* [Strings](#str)
    * [Pattern Matching](#str-pattern)
* [Math](#math)
    * [Bitwise Logic](#math-bit)
* [Types](#cast)
* [Time](#time)
* [System](#system)
* [Running and Loading](#run)
* [Error Handling](#error)
* [JSON and MJSON](#json)
* [Threading](#threading)
* [Others](#other)

NOTE: Not all functions are monkey patch safe!!!
Implementations may vary in how they are registered
and thus may not be guaranteed as safe for monkey patching.

## <a id="io-text"></a>Text IO

* `println(...values)`

    Print the given values, each separated with a space,
    and print a newline.

* `print(...values)`

    Print the given values, each separated with a space,
    does not print a newline.

* `input(prompt: "string"="") -> "string"`

    Print the prompt and wait for user input.

## <a id="io-file"></a>File IO

* `open(file: "string", mode: "string") -> "file"`

    Open a file, uses C `fopen`.

* `fdopen(fd: "int", mode: "string") -> "file"`

    Open a file descriptor.

* `fdredirect(to_fd: "[int,file]", from_fd: "[int,file]") -> "int"`

    Redirect `from_fd` into `to_fd` and return `from_fd`

* `fileno(file: "file") -> "int"`

    Return the file as a file descriptor.

* `fread(file: "file", num: "int") -> "string"`

    Read a certain amount of characters.

* `freadline(file: "file") -> "string"`

    Read a line, excludes the newline.
    When an EOF is encounterd but still has remaining characters
    or in a situation the end of the file doesnt have an empty line at the end,
    the remaining characters are still returned.

* `fread_all(file: "file") -> "string"`

    Read the entire file.

* `fread_bytes(file: "file", num: "int") -> "list[int]"`

    Read a certain amount of bytes.

* `fread_all_bytes(file: "file") -> "list[int]"`

    Read the entire file as bytes.

* `fprint(file: "file", value: "string")`

    Print the string into the file.

* `fprint_bytes(file: "file", value: "list[int]")`

    Print the bytes into the file.

* `ftell(file: "file") -> "int"`

    Return the current cursor position.

* `fseek(file: "file", offset: "int", whence: "int") -> "int"`

    Exactly like C fseek.
    For whence use the values `SEEK_CUR`, `SEEK_SET`, and `SEEK_END`

* `fclose(file: "file")`

    Close a file.

* `close(fd: "int")`

    Close a file descriptor.

### Variables related to File IO

* `SEEK_CUR`, `SEEK_END`, and `SEEK_SET`

    Integer values used for the `whence` paramater in `fseek`.

* `stderr`

    Standard error file.

* `stdout`

    Standard out file.

* `stdin`

    Standard in file. (safe for piping data in)

* `stderr_fd`

    Standard error file descriptor.

* `stdout_fd`

    Standard out file descriptor.

* `stdin_fd`

    Standard in file descriptor. (safe for piping data in)

## <a id="file-ops"></a>File Operations

* `file.exists(path: "string") -> "bool"`

    Check if a file exists.

* `file.is_file(path: "string") -> "bool"`

    Check if a path is a file.

* `file.is_dir(path: "string") -> "bool"`

    Check if a path is a directory.

* `file.list_dir(path: "string") -> "list[dict]"`

    Return the contents of a directory.
    Return a list of dicts with the following keys:
    
    * "name"
    
        File name.
    
    * "type"
    
        File type.
        * "d" for directory
        * "f" for file
        * "?" for others

    * "created_on"

        Unix timestamp on when the file was created.

    * "modified_on"

        Unix timestamp on when the file was last modified.

* `file.resolve(path: "string") -> "string"`

    Return the resolved path by iterating through the search paths and looking for a file.
    If the file is not found the path is returned as it is.

* `file.transform(path: "string") -> "string"`

    Return the transformed path regardless if the path exists or not.
    Allows for environment variables by using `${name}`.
    An example for getting the file path for some file in the home directory would be
    `file.transform("${HOME}/some_file.txt")`

## <a id="list"></a>Lists

* `[item1, item2, item3, ..., itemN]`

    Standard list syntax in MiLa.

* `list(item1, item2, item3, ..., itemN) -> "list"`

    List constructor. Same as using the list syntax.
    (calls the same underlying constructor)

* `list.append(list: "list", item)`

    Append an item to the given list.
    
* `list.pop(list: "list") -> "any"`

    Pop an item, returns `null` if no items are in the list.

* `list.len(list: "list") -> "int"`

    Get the length of a list.

* `list.contains(list: "list", item: "any") -> "bool"`

    Check if an item exists in the list (equality check)

* `list.deconstruct(pattern: "list", list: "list") -> "dict"`

    Deconstruct a list into a dict.<br>
    Example: `list.deconstruct("[...a, b]", [90, 70, 80])`
    would become `[@ "a"=[90, 70], "b"=80]`

* `some_list[index]`

    Syntax to index a list item.
    Returns `null` when it isn't found.

* `set some_list[index] = value;`

    Set a lists item.

## <a id="dict"></a>Dictionaries

Dictionaries in MiLa uses a djb4 hash function,
this functions seed value can be customized if needed.

* `[@ key1=val1, key2=val2, key3=val3, ..., keyN=valN]`

    Standard dict syntax.

* `dict(key1, val1, key2, val2, key3, val3, ..., keyN, valN) -> "dict"`

    Dictionary constructor.

* `dict.rem(d: "dict", key: "str")`

    Remove a key-value pair from a dict.
    Does nothing when the key isn't found.

* `some_dict[key]`

    Reading a key-value pair from a dict.
    Returns `null` when it isn't found.

* `set some_dict[key] = value;`

    Set a dicts item.

## <a id="sort"></a>Sorting

* `min(lst: "list") -> any`

    Return the smallest value within the list (any value that supports comparison)

* `max(lst: "list") -> any`

    Return the biggest value within the list (any value that supports comparison)

* `qsort(obj: "list", function: "callable") -> "list"`

    Sort the given list, return the sorted list.
    The function accepts two arguments a and b, the function needs to return these values
    in correlation of which value is bigger. A positive value means a is greater than b, a negative value
    means b is greater than a, 0 means they are equal. So in most cases function may just as well be:
    ```MiLa
    fn compare(a, b) { return a - b; }
    ```
    The qsort function works as it does in the GNU C standard library.

## <a id="func"></a>Functional Stuff

* `reduce(lst: "list<T>", func: "function") -> "list<T>"`

    Enumerate each item of the list `lst` with the function `func` which receives the accumulator and the current item in that order.

* `map(lst: "list<T>", func: "function") -> "list<T>"`

    Enumerate each item of the list `lst` with the function `func`.

* `filter(lst: "list<T>", func: "function") -> "list<T>"`

    Enumerate each item of the list `lst` with the function `func`,
    the item will only get collected if `func` returns true for that item of `lst`.

## <a id="env"></a>Environments

* `env.set(name: "string", value: "any") -> int`

    Sets a variable in which scope has the pre-existing variable specified in `name`.
    If there are no variables in any subsequent scope, it sets the variable in the current scope.
    The function returns `1` when it fails to set the variable, this can happen if it finds a binding BUT is a constant,
    otherwise it returns `0` on success.

* `env.set_local(name: "string", value: "any") -> int`

    Sets a variable in the local scope with the specified name `name`.
    The function returns `1` if the variable `name` already exists and is constant otherwise 
    on success it returns `0`.

* `env.get(name: "string") -> "any"`

    Return the variable specified in `name`.
    Return `null` when the variable specified by `name` is not found or is not set.

* `env.get_names() -> "list[str]"`

    Returns a list of variable names found in the current scope.

* `env.get_type(name: "string") -> "string"`

    Returns a string representing the type of a variable.
    It returns the most shallowest binding.
    ```MiLa
var num: "int"= 0;
{
    var num: "float" = 0.0;
    println(env.get_type("num")); // float
}
    ```

* `export(d: "dict[str, any]")`

    Accepts a dictionary.
    Exports to the surrounding scope.

## <a id="str"></a>Strings

* `str.slice(str: "string", index: "int", len: "int") -> "string"`

    Slice a string. Note MiLa strings are immutable.

* `str.index(str: "string", index: "int") -> "string"`

    Index a character in a string.

* `str.patch(str: "string", needle: "string", replacement: "string") -> "string"`

    Replace every occurrence of the needle with the given
    replacement.

* `str.substitute([name: "string", name: "string"] ..., str: "any") -> "string"`

    Substitute pairs of aa value `value` in every occurrence of its paired `name`.
    Meant for code blocks.
    Syntax:
    * `${name}` replace the occurrence with the value.
    * `${name!}` replace the occurrence with the representation of the value.

    Example:
    * `str.substitute("name", "Ren", "age", 17, "${name!} ${age}") == "Ren 17"`
    * `str.substitute("name", "Ren", "age", 17, "${name} ${age}") == "\"Ren\" 17"`

    Unlike `str.patch` it will not freely replace every occurrence.
    If the string `str` has strings and string blocks, it will not be substituted.
    Example `str.substitute("name", "Ren", "age", 17, "${name!} ${age} !{ ${age} } \"${name}\"") == "Ren !{ ${age} } \"${name}\"`

* `str.copy(str: "string") -> "string"`

    Copy a string.

* `str.len(str: "string") -> "int"`

    Get the length of a string.

* `str.pop_f(str: "string") -> "string"`

    Pop the first character of a string.

* `str.pop_b(str: "string") -> "string"`

    Pop the back of the string.

* `str.split(str: "string", delim: "string") -> "list[string]"`

    Split the string into a list of strings.

* `str.wqsplit(str: "string") -> "list[string]"`

    Split the string into a list strings.
    Delimetors are whitespace and does process quotes.<br>
    Example: `str.wqsplit(!{test "this has a space" '"mixed quotes"' "quote -> \""})`<br>
    Is: `["test", "this has a space", "\"mixed quotes\"", "quote -> \""]`

* `str.cqsplit(str: "string") -> "list[string]"`

    Split the string into a list strings.
    Delimetors are commas and does process quotes.<br>
    Example: `str.cqsplit(!{test,"this has a space",'"mixed quotes"',"quote -> \""})`<br>
    Is: `["test", "this has a space", "\"mixed quotes\"", "quote -> \""]`

* `str.shsplit(str: "string") -> "list[string]"`

    Split the stirng into a list of strings
    in the way a shell would.

* `str.join(delim: "string", items: "list") -> "string"`

    Join a list of items into a string joined by the delim string.

* `str.startswith(str: "string", prefix: "string") -> "bool"`

    Check if a string has a prefix of the given prefix string.

* `str.endswith(str: "string", suffix: "string") -> "bool"`

    Check if a string has a suffix of the given suffix string.

* `str.contains(str: "string", needle: "string") -> "bool"`

    Check if a substring exists in string.

* `str.caseless_contains(str: "string", needle: "string") -> "bool"`

    Check if a substrinf exists in string
    regardless of the character's cases.

* `str.find(str: "string", needle: "string") -> "int"`

    Find the occurrence of the needle in string
    and return the index of the first character.

* `str.caseless_find(str: "string", needle: "string") -> "int"`

    Find the occurrence of the needle in string
    and return the index of the first character,
    disregarding the character's cases.

* `str.match_replace(str: "string", pattern: "string", replacement: "string") -> "string"`

    Find every match of `pattern` in `str` and replace it with `replacement`.

* `str.match_find(str: "string", pattern: "string") -> "int"`

    Find the first match from the left of `pattern` in `str` and return the index to the first character of the match.

* `str.match_findx(str: "string", pattern: "string") -> "list[int]"`

    Find the first match from the left of `pattern` in `str` and return the index to the first character of the match
    as the first item and return the length of the match as the second item.

* `str.toupper(str: "string") -> "string"`

    Self explanatory name.

* `str.tolower(str: "string") -> "string"`

    Self explanatory name.

* `str.stripl(str: "string") -> "string"`

    Strip all whitespace from the left.

* `str.stripr(str: "string") -> "string"`

    Strip all whitespace from the right.

* `str.isalpha(str: "string") -> "bool"`

    Return true if every charater is alphabetical.
    Depends on your locale.

* `str.isalnum(str: "string") -> "bool"`

    Return true if every character is alphanumeric.
    Depends on your locale.

* `str.isspace(str: "string") -> "bool"`

    Return true if every character is a whitespace character.
    These include `\n`, `\t`, ` `, `\v`, `\f`, and `\r`

* `str.isdigit(str: "string") -> "bool"`

    Return true if every character is a digit.

* `str.isxdigit(str: "string") -> "bool"`

    Return true if every character is a hexadecimal digit.

* `str.islower(str: "string") -> "bool"`

    Return true if the string with every alphabetic character is in its uppercase form.

* `str.isupper(str: "string") -> "bool"`

    Return true if the string with every alphabetic character is in its lowercase form.

* `istring(str: "string") -> "istring"`

    Turn the string into an iterable string.

* `ascii.from_int(char: "int") -> "string"`

    Self explanatory name.

* `ascii.from_string(char: "string") -> "int"`

    Self explanatory name.

## <a id="str-pattern"></a>Pattern Matching

Semantically this is equivalent to file globbing but do
note we only implement a subset of common globbing syntax and
have added new constructs (`?` and `{..}` which are not always expressable in some globbing engines)

* `c` match `c`

* `?` match any single character

* `*` match any string (with backtracking)

* `[set]` match any single character seen in the set

    You can use ranges `a-z` inside the set.
    These ranges are not just alphanumerical but based in the ascii codes of the
    characters thus `a-Z` means `a-z`, `{-[` (contains control characters, and range `A-Z`.

* `{set}` match a run of characters seen in the set (with backtracking)

    Likewise with the `[...]` syntax, you can use ranges here.

* Escape with `\`, only the opening brackets are necessary to escape the syntax.

## <a id="math"></a>Math

Self explanatory names.

* `floor(f: "float") -> "float"`
* `ceil(f: "float") -> "float"`
* `sqrt(f: "float") -> "float"`
* `sin(f: "float") -> "float"`
* `cos(f: "float") -> "float"`
* `tan(f: "float") -> "float"`
* `atan2(f: "float") -> "float"`
* `pow(f: "float") -> "float"`
* `fabs(f: "float") -> "float"`
* `abs(i: "int") -> "int"`

### <a id="math-bit"></a>Bitwise Logic

* `and(a: "int", b: "int") -> "int"`
* `xor(a: "int", b: "int") -> "int"`
* `not(a: "int") -> "int"`

## <a id="cast"></a>Types

Self explanatory names.

* `cast.int(s: "string") -> "int"`

    Cast a string into an interger.

* `cast.float(s: "string") -> "float"`

    Cast a string into a float.

* `cast.str(a: "any") -> "string"`

    Cast any value into a string.

* `cast.i2u(i: "int") -> "uint"`

    Cast an integer to an unsigned integer.

* `cast.u2i(u: "uint") -> "int"`

    Cast an unsigned integer into a signed integer.

* `cast.i2f(i: "int") -> "float"`

    Cast an integer into a float.

* `cast.f2i(f: "float") -> "int"`

    Cast a float into an integer.

* `typeof(a: "any") -> "string"`

    Return the type of the given value.

* `as_opaque(any) -> "opaque"`

    Cast any type into an opaque.<br>
    May only work for certain primitives like:
    
    * int
    * float
    * uint
    * string

* `from_opaque(type: "string", opaque: "opaque") -> "any"`

    Cast an opaque into a type.<br>
    Supports these strings for `type`:
    
    * "string"
    * "owned_string"
    * "int"
    * "uint"
    * "float"
    * "long"
    * "ulong"
    * "char"
    
    These correspond to a C type not MiLa types.
    Under the hood MiLa int variations are actually "long" and
    "ulong".

* `repr(any: "any") -> "string"`

    Cast a string to its representation.
    Useful for logging.

* `repr_raw(any: "any") -> "string"`

    Ignore the values set representation
    and use only the built in representations.

* `own(opq: "opaque") -> "owned_opaque"`

    Cast an opaque to an owned_opaque.
    Use cautiously, otherwise you may cause memory issues.

* `unown(opq: "owned_opaque") -> "opaque"`

    Cast an owned_opaque to an opaque.
    Use cautiously, otherwise memory leaks may happen.

* `is_numeric(any: "any") -> "bool"`

    Returns true if a type is numeric.
    This returns true for `int`, `uint`, and `float` and does not
    care even if an object has an overload or if a value has BMethodBinop.

## <a id="time"></a>Time

Theres no date object shenanigans if theres no date object.

* `get_time() -> "float"`

    Returns unix timestamp.

* `get_time_monotonic() -> "float"`

    Returns a monotonic timestamp.

* `time_sleep(sec: "int")`

    Sleep for a specified amount of seconds.

* `time_sleep_ms(sec: "int")`

    Sleep for a specified amount of miliseconds.

* `strftime(fmt: "string", tm: "tm") -> "string"`

    C strftime wrapper.

* `get_tm_local(time: "float") -> "tm`

    Get a `tm` struct for local time.
    Accepts unix timestamp.
    Constructs from the given unix timestamp.

* `get_tm_gmt(time: "float") -> "tm`

    Get a `tm` struct for gmt timezone.
    Accepts unix timestamp.
    Constructs from the given unix timestamp.

## <a id="system"></a>System

* `system(cmd: "string") -> "list(int, int)"`

    Run a command.
    Returns the commands return code and the signal that terminated the process.

* `sys.get_platform() -> "string"`

    May return the following strings:
    
    * "win" (tested)
    
    * "android" (tested)
    
    * "linux"

        Tested on:
        * Arch linux
        * Android
        * ML/Linux (my own distro)
    
    * "web" (deprecated)

        Not a primary target
    
    * "mach" (not tested yet)
    
    * "ios" (not tested yet)

    * "tvOS" (not tested yet)
    
        Added as a joke
    
    * "apple" (not tested yet)
    
        Fall back if not on Mach, iOS, and tvOS
    
    * "unix" (not tested yet)
    
         Plausible if ported properly.
    
    * "unknown" (highly unstable)

        We presume a unix/posix system (or at least a posix like system with mingw),
        this is uncharted territory

* `sys.get_arch() -> "string"`

    May return the following strings:
    
    * "x86_64" (tested)
    
    * "x86" (tested)
    
    * "arm64" (tested)
    
    * "arm" (not tested yet)
    
    * "riscv" (not tested yet)
    
    * "ppc" (not tested yet)
    
    * "mips" (not tested yet)
    
    * "unknown" (good luck)

        We assume the following for optimizations regarding memory:
        * CHAR_BIT == 8
        * sizeof(long) == 8 (64 bits)
        * sizeof(void*) == 8 (64 bits)
        * sizeof(double) == 8 (64 bits)
        But as long as these are equal, theres no doubt its plausible to port.

* `sys.get_pid() -> "int"`

    Returns the interpreter's PID.

* `sys.getenv(name: "string") -> "int"`

    Retrieves a environment variable and returns the string value.
    If the environment variable is unset, the function returns null.

* `sys.setenv(name: "string", value: "string") -> "int"`

    Sets an environment variable.

* `sys.get_distro() -> "string"`

    For linux systems only.
    Returns the pretty name of a linux distribution.

## <a id="run"></a>Execution and Loading

* `run(file: "string") -> "any"`

    May return the scripts final statements value.
    Files may use the `return` keyword to return
    a value.

* `require(file: "string") -> "any"`

    Like run it runs the given file and returns its
    return value ***BUT*** caches the result.
    If a module has initialization logic and is required per run,
    avoid using this function is it only runs the file once.
    <br><br>
    Note the cache is accessible for every interpreter in an interpreter instance.
    IE `mila file.mila` and any scripts ran or required by `file.mila` share the cache.
    The cache is in `__modules` as a dictionary, however do note it is not recommended
    to modify this as threads could be modifying it, moreover it is thread safe internally.

* `invoke(file: "string") -> "any"`

    Similar to `run` ***BUT*** runs the file as it
    was invoked from the CLI hence the function name.
    This triggers the execution of "init.setup-mila" files
    when present.
    <br><br>
    If you dont want to invoke files, using `run` instead
    is highly advisable.

* `eval(code: "string") -> "any"`

    Run a string.

* `load(file: "string")`

    Load a native library for MiLa.

## <a id="error"></a>Error Handling

* `exit(code: "int"=0) -> "tagged_error!"`

    Exit with the error code `code`.
    Returns a catchable error `Exit` (E_EXIT)

* `abort() -> "!"`

    Call C abort.
    NOTICE!!! THIS DOES NOT RUN THE INTERPRETER CLEANUP MACHINERY!!!
    Thus if called within scripts that expect the interpreter to run its
    cleanup macinery, will cause problems such as locks not being unlocked,
    unfreed memory, unclosed files, ivalid states, etc.

* `report(message: "string") -> "error!"`

    Raise an error with the provided message.

* `report_tagged(tag: "int", message: "string") -> "tagged_error!"`

    Raise a tagged error with the provided tag and message.

* `assert(cond: "bool", message: "string") -> "tagged_error?"`

    Raise an E_ASSERT error with the given message if the condition
    `cond` is false.

### Variables for errors

* E_EXIT

    Exits.
    Using `exit()` adds a functionality of providing an exit code.
    It is recomended to use error codes above 20 as 20 and below error codes
    will be reserved for future errors.

* E_GENERIC

    Generic error. (this is the error type for untagged errors)

* E_SYNTAX_ERROR

    A kind of fatal error for syntax.

* E_FATAL

    Generic fatal error.

* E_PRE_RUNTIME

    Generic error for preruntime logic.
    
* E_RUNTIME

    Generic error for runtime logic.

* E_ASSERT

    Generic error for failed asserts.

* E_THREAD_HALT

    A force propagated non fatal error.
    Simply stops the thread that this is raised in,
    if used in the main interpreter this just exits
    and doesnt print anything.

## <a id="json"></a>JSON and MJSON

* `json.loads(json: "string") -> "any"`

    Loads a json string as MiLa types.

* `json.dumps(mila: "any") -> "string"`

    Dumps a MiLa type as json.

* `json.dumps_io(file: "file", mila: "any") -> "string"`

    Dumps a MiLa type as json directly into a file.

* `mjson.loads(mjson: "string") -> "any"`

    Loads an mjson string as MiLa types.

* `mjson.dumps(mila: "any") -> "string"`

    Dumps a MiLa type as mjson.

* `mjson.dumps_io(file: "file", mila: "any") -> "string"`

    Dumps a MiLa type as mjson directly into a file.

## MJSON vs JSON

* MiLa - JS Object Notation

    Is just json with MiLa lambdas.
    MJSON does not allow expression as values and thus
    does not execute code even when loading an mjson file.

    ```MiLa
    {
        "add": fn(a: "int", b: "int") -> "int" {
            return a + b;
        }
    }
    ```

* JSON (MiLa implementation)

    Supports:
    - Trailing Commas
    - Multi line and single line comments
    - Identifiers as keys
    
    Note every standard JSON is valid MJSON.
    Using `json.dumps` normalizes against our features ensuring ISO JSON compliance.

## <a id="threading"></a>Threading

Note these arent threads in some scheduler implementation, it actual threads via
pthreads, thus some conveniences are just not available or forced unto us by platform
requirements.

* `thread.make(func: "function", on_kill: "function") -> "int"`

    Create a thread and run it immediately, returns a thread ID.
    `on_kill` runs when the thread ends
    on interpreter halt this still runs except for signal interupts
    <br><br>
    `func` sigature: `fn(thread_id: "int") -> "any"`<br>
    `on_kill` signature: `fn(thread_id: "int", cause: "string") -> "null"`

* `thread.defer(func: "function", on_kill: "function") -> "int"`

    Similar to `thread.make` but needs to be ran manually by `thread.run`.

* `thread.start(thread_id: "int")`

    Runs a deferred thread.

* `thread.join(thread_id: "int") -> "any"`

    Wait for a thread.
    Returns the threads return value. (yay no IPC)

* `thread.cancel(thread_id: "int")`

    Send a cancel signal to a thread.
    If the thread doesnt call `thread.check_cancel` the signal wont get processed.

* `thread.check_cancel(thread_id: "int")`

    Checks if a cancel signal has been sent.
    Must be called inside threads that might be cancelled.
    This exists because MiLa threads are cooperative.
    Even if we use pthreads underneath, we need to comply with platforms
    such as Android (google hates non cooperstive threading on mobile)

* `thread.set_daemon(thread_id: "int")`

    Turn a thread into a deamon thread.

* `thread.get_pthread_id(thread_id: "int") -> "int"`

    Useful for debugging.
    Returns pthread id rather than MiLa handled thread IDs.

* `thread.status(thread_id: "int") -> "int"`

    Returns these values:
    
    * 0: pending
    * 1: running
    * 2: done

* `thread.mutex() -> "mutex"`

    Create a mutex.

* `thread.mutex_lock(mutex: "mutex")`

    Lock a mutex.

* `thread.mutex_unlock(mutex: "mutex")`

    Unlock a mutex.

* `thread.dump(thread_id: "int")`

    Prints thread info.

## <a id="other"></a>Miscellaneous

* `_breakpoint()`

    Trigger a breakpoint trap.
    NOTICE: not all platforms may support this

* `crandom() -> "int"`

    Returns random integers. as per `random(3)` in the libc implementation.

* `random(min: "int", max: "int") -> "int"`

    Returns a random number from the specified range
    (exclusive)

* `srandom(seed: "int")`

    Sets the seed for random numbers.
    This is important for getting actual random numbers.

* `range(start: "int", stop: "int", step: "int"=1) -> "range"`

    Returns a range iterator which when used in a foreach would create an iterator
    which starts from the value provided in `start` and steps `step` amount of times
    per iteration until the next value overshoots `end`.
    `range(0, 10, 2)` would be 0, 2, 4, 6, and 8, stopping before 10.

* `hash(any: "any") -> "int"`

    Hash any value.
    Uses djb4.

* `hash._get_seed() -> "int"`

    Get the seed for hashing values.
    By default this is `5381`

* `hash.set_seed(seed: "int")`

    Set the seed for hashing.
