// isbn2bibtex - command line entry point. All logic lives in isbn2bibtex.cpp.
#include "isbn2bibtex.hpp"

int main(int argc, char** argv) {
    const i2b::CurlGlobal curl_global;
    return i2b::guarded_run(i2b::args_from_argv(argc, argv), i2b::run);
}
