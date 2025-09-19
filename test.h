#pragma once

#include <cstdlib>
#include <iostream>

template <typename Left, typename Right>
void assert_equal_impl(int line, const Left& left, const char* left_name, const Right& right, const char* right_name) {
    if (left == right) {
        return;
    }
    std::cerr << "Assertion failure on line " << line << ". Asserted: " << left_name << " == " << right_name
        << "\nbut\t" << left_name << " is: " << left << "\nand\t"
        << right_name << " is: " << right << '\n' << std::flush;
    std::abort();
}

#define assert_equal(LEFT, RIGHT) \
    assert_equal_impl(__LINE__, (LEFT), #LEFT, (RIGHT), #RIGHT)
