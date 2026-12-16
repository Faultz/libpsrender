# String Module

String manipulation and formatting utilities.

## Case Conversion

```cpp
#include <libpsutil.h>

std::string lower = psutil::string::to_lower("Hello World");
// Result: "hello world"

std::string upper = psutil::string::to_upper("Hello World");
// Result: "HELLO WORLD"
```

## Wide String Conversion

```cpp
std::wstring wide = psutil::string::to_wide("Hello");
std::string narrow = psutil::string::to_narrow(L"Hello");
```

## String Testing

```cpp
// Check prefix/suffix
bool starts = psutil::string::begins_with("HelloWorld", "Hello");  // true
bool ends = psutil::string::ends_with("file.txt", ".txt");         // true

// Contains substring
bool has = psutil::string::contains("Hello World", "World");       // true
bool hasInsensitive = psutil::string::contains("HELLO", "hello", false);  // true

// Check if contains any of multiple substrings
std::vector<std::string> patterns = {"error", "warning", "fatal"};
bool hasAny = psutil::string::contains(logLine, patterns);

// Character type checks
bool numeric = psutil::string::is_numeric("12345");      // true
bool integer = psutil::string::is_integer("-42");        // true
bool alpha = psutil::string::is_alphabetic("Hello");     // true
```

## String Manipulation

```cpp
// Reverse
std::string rev = psutil::string::reverse("Hello");  // "olleH"

// Replace
std::string replaced = psutil::string::replace("Hello World", "World", "PS4");
// Result: "Hello PS4"

// Erase
std::string erased = psutil::string::erase("Hello World", " World");
// Result: "Hello"
```

## Splitting and Joining

```cpp
// Split string
std::vector<std::string> parts = psutil::string::split("a,b,c", ",");
// Result: {"a", "b", "c"}

// Tokenize (single char delimiter)
std::vector<std::string> tokens = psutil::string::tokenize("a b c", ' ');

// Join vector
std::string joined = psutil::string::join({"a", "b", "c"}, ", ");
// Result: "a, b, c"

// Concatenate from index
std::string concat = psutil::string::concatenate({"a", "b", "c"}, '-', 1);
// Result: "b-c"
```

## Formatting

```cpp
// Printf-style formatting
std::string msg = psutil::string::format("Player %s: %d HP", name, health);

// Shorthand alias
std::string msg = psutil::string::va("Value: %d", value);

// Wide string formatting
std::wstring wmsg = psutil::string::format(L"Score: %d", score);
```

## Type Conversion

```cpp
// To string
std::string str = psutil::string::to_string(42);
std::string str = psutil::string::to_string(3.14f);

// From string
int value = psutil::string::from_string<int>("42");
float fval = psutil::string::from_string<float>("3.14");
```

## Array Conversion

```cpp
// Vector to C-style array
const char** arr = psutil::string::vector_to_pointer_array(stringVec);

// C-style array to vector
std::vector<std::string> vec = psutil::string::pointer_array_to_vector(arr, count);
```
