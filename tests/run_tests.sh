#!/usr/bin/env bash
set -euo pipefail

BIN="./beru"
ulimit -Sn 256 # so a leaked file descriptor fails quickly
PASS=0
FAIL=0

mkdir -p tests/.tmp # for the files that tests write

expect_run() {
    local file="$1"
    local expected="$2"
    local actual
    if actual=$("$BIN" run "$file" 2>&1 </dev/null); then
        if [ "$actual" = "$expected" ]; then
            echo "PASS run $file"
            PASS=$((PASS + 1))
        else
            echo "FAIL run $file: expected '$expected', got '$actual'"
            FAIL=$((FAIL + 1))
        fi
    else
        echo "FAIL run $file: exited non-zero: $actual"
        FAIL=$((FAIL + 1))
    fi
}

expect_err() {
    local file="$1"
    local substr="$2"
    local out
    if out=$("$BIN" check "$file" 2>&1); then
        echo "FAIL check $file: expected error containing '$substr', but passed"
        FAIL=$((FAIL + 1))
    else
        if echo "$out" | grep -qF "$substr"; then
            echo "PASS check $file"
            PASS=$((PASS + 1))
        else
            echo "FAIL check $file: expected '$substr', got '$out'"
            FAIL=$((FAIL + 1))
        fi
    fi
}

# Checking must stay fast when loops are nested deeply.
expect_fast_check() {
    local file="$1"
    local out
    if out=$(timeout 5 "$BIN" check "$file" 2>&1); then
        echo "PASS fast check $file"
        PASS=$((PASS + 1))
    else
        echo "FAIL fast check $file: failed or took over 5 seconds: $out"
        FAIL=$((FAIL + 1))
    fi
}

# Fails if a program holds on to memory or threads. The limit is in KB; threads
# need a high one because each reserves address space.
expect_run_limited() {
    local file="$1"
    local expected="$2"
    local limit="$3"
    local actual
    local program="tests/.tmp/limited"
    # Build first, so the limit is only on the program and not the C compiler.
    if actual=$("$BIN" build "$file" -o "$program" 2>&1 && ulimit -Sv "$limit" && "$program" 2>&1 </dev/null) &&
        [ "$actual" = "$expected" ]; then
        echo "PASS limited run $file"
        PASS=$((PASS + 1))
    else
        echo "FAIL limited run $file: expected '$expected', got '$actual'"
        FAIL=$((FAIL + 1))
    fi
}

expect_run_err() {
    local file="$1"
    local substr="$2"
    local out
    if out=$("$BIN" run "$file" 2>&1); then
        echo "FAIL run $file: expected runtime error containing '$substr', but succeeded with '$out'"
        FAIL=$((FAIL + 1))
    else
        if echo "$out" | grep -qF "$substr"; then
            echo "PASS run-err $file"
            PASS=$((PASS + 1))
        else
            echo "FAIL run $file: expected '$substr', got '$out'"
            FAIL=$((FAIL + 1))
        fi
    fi
}

# Code without a usable 'main' can be checked and turned into C, but it is not a
# program that can be built or run.
expect_no_program() {
    local file="$1"
    local substr="$2"
    local output="tests/.tmp/no_program"
    local out
        rm -f "$output"
    if ! out=$("$BIN" check "$file" 2>&1); then
        echo "FAIL no program $file: check failed: $out"
        FAIL=$((FAIL + 1))
    elif ! out=$("$BIN" emit "$file" | cc -std=c11 -fsyntax-only -Iruntime -x c - 2>&1); then
        echo "FAIL no program $file: emitted C does not compile: $out"
        FAIL=$((FAIL + 1))
    elif out=$("$BIN" build "$file" -o "$output" 2>&1) || [ -e "$output" ] || ! grep -qF "$substr" <<<"$out"; then
        echo "FAIL no program $file: build should fail with '$substr', got '$out'"
        FAIL=$((FAIL + 1))
    elif out=$("$BIN" run "$file" 2>&1) || ! grep -qF "$substr" <<<"$out"; then
        echo "FAIL no program $file: run should fail with '$substr', got '$out'"
        FAIL=$((FAIL + 1))
    else
        echo "PASS no program $file"
        PASS=$((PASS + 1))
    fi
}

expect_run tests/ok_own_print.beru $'hello\nhello\n42\ntrue'
expect_run tests/ok_borrow.beru $'42\ndone'
expect_run tests/ok_pipe_spawn.beru $'7\n4096'
expect_run tests/ok_pipe_inputs.beru $'1\n2\n3\n4\n5\n1\n6'
expect_run tests/ok_returned_fields.beru $'7\nabcd\n5\n9\n1\n7\n5\n7\nabcd\n7\n3\ndone'
expect_run tests/ok_eval_order_calls.beru $'20\n20\n0\n7\n0\ntrue\ntrue\n7\n0\n35'
expect_run tests/ok_rebound_input.beru $'2\n11\n12\n2\n12\n3\n0'
expect_run tests/ok_assign_into_returned.beru $'1\ndone'
expect_run tests/ok_statements_on_one_line.beru $'3\n1\nless\n2'
expect_run tests/ok_main_succeeds.beru $'works'
expect_run tests/ok_main_returns_owned.beru $'1'
expect_run tests/ok_long_chains.beru $'300\n300\n299'
expect_run tests/ok_request_reply_pipes.beru $'4\ndone'
expect_run tests/ok_gen_ref.beru $'10\n10\n10'
expect_run tests/ok_list.beru $'3\n25\n65'
expect_run tests/ok_move_list.beru $'20\n15\n123'
expect_run tests/ok_struct_owns_list.beru "42"
expect_run tests/ok_struct_owns_pipe.beru "5"
expect_run tests/ok_struct_cleanup.beru $'2\n6\n3\n4\nitems\n4\n0\n2\n9\nno store'
expect_run tests/ok_references_everywhere.beru $'30\n7\n7\ntrue'
expect_run tests/ok_long_names.beru $'6\n5\nab'
expect_run tests/ok_defer_gives_away.beru $'1\n1'
expect_run tests/ok_use_then_give_away.beru $'true\ntrue\n33\n34\n1\n1\n0\n1'
expect_run tests/ok_struct_closes_files.beru "300"
expect_run tests/ok_struct_into_container.beru $'1\ntrue\n3\n4'
expect_run tests/ok_container_cleanup.beru "300"
expect_run tests/ok_closed_pipe_struct.beru $'true\npipe is closed\ntrue'
expect_run tests/ok_closed_pipe_fields.beru $'0\nint: pipe is closed\nbool: pipe is closed\nef\nstr: pipe is closed\nlist: pipe is closed\nmap: pipe is closed\nsock: pipe is closed\npipe: pipe is closed\nstruct: pipe is closed\n21\ncd\nowning struct: pipe is closed\nwhile waiting: pipe is closed'
expect_run tests/ok_eval_order.beru $'2\n7\n7\n7\n1\n2\n7\n5'
expect_run tests/ok_eval_order_refs.beru $'2\n2\na-ba\ntrue\n3\ntrue\n18\n4\n7\nab'
expect_fast_check tests/ok_nested_loops.beru
expect_run tests/ok_move_paths.beru $'3\n12\n1\n21\n5\n1\n1\n1\n1\n1'
expect_run tests/ok_reference_paths.beru $'1\n1\n12\n1\n2\nbefore\n1\n7\n8\n8\n1\n1\n2\n1\n9\n1\n1\n1\n1'
expect_run tests/ok_pipe_shared_field.beru $'5\n6'
expect_run tests/ok_copy_plain_struct.beru $'2\na'
expect_run tests/ok_gen_list_ref.beru $'2\n22'
expect_run tests/ok_str.beru $'hello world\n11\ntrue\ntrue\ntrue'
expect_run tests/ok_return_owned.beru $'true\n5\nline'
expect_run tests/ok_owned_in_place.beru $'43\ntrue\nhi\n7\nping'
expect_run tests/ok_same_names.beru $'6\ntext\n11\n2\n1\n3\n2\n3\ninner\n8\n7\n6\n4\n9'
expect_run tests/ok_same_names_defer.beru $'7\n2\nouter\n1\nfour\n3\ninner\nouter error'
expect_run tests/ok_same_names_references.beru $'2\n1'
expect_run tests/ok_same_names_closes_files.beru "300"
expect_run tests/ok_file_io.beru $'true\ntrue\ntrue\ntrue\n11\ntrue\nfalse'
expect_run tests/ok_sec_fixes.beru $'a??/b\n5\ntrue\ntrue\n2'
expect_run tests/ok_list_of_lists.beru $'190\n106\nab\n7\n8\ntrue\n1\n9'
expect_run tests/ok_list_closes_files.beru "200"
expect_run tests/ok_pipe_of_lists.beru $'499500\ntrue\nhello\npipe is closed'
expect_run tests/ok_pass_saved_reference.beru $'1\n2\n2\n2\n2\n33\n6\n2\n3'
expect_run tests/ok_save_input_reference.beru $'3\n4\n8\n1\n6\n1\ntrue\nab\n2\ncd\nabcd\n2\nef\n8'
expect_run tests/ok_reference_in_handler.beru $'5\n3\nbad!\n4\n4\nbad!\n4\nbad!'
expect_run tests/ok_pipe_references.beru $'3\n3\n4\n11\n6\n7\n8\n20000\n9\npipe is closed\nab\n11\n12\npipe is closed'
expect_run tests/ok_call_on_returned_reference.beru $'4\n5\n1\npipe is closed'
expect_run tests/ok_reference_equality.beru $'true\nfalse\ntrue\nfalse\ntrue\ntrue\nfalse\ntrue\nfalse\ntrue\ntrue\nfalse\ntrue\ntrue\nfalse\ntrue\nfalse\ntrue\ntrue\nfalse\ntrue\ntrue\ntrue\ntrue\ntrue\ntrue'
expect_run tests/ok_pipe_equality.beru $'true\nfalse\ntrue\ntrue\nfalse\ntrue\nfalse\ntrue'
expect_run tests/ok_change_through_paths.beru $'2\n5\ntrue\n4\n3\n9'
expect_run tests/ok_methods_on_results.beru $'2\n5\n0\n2\n4\n2\n5\n2\n2\n1\ntrue\nfalse\n1\n0\n30\nannie!\nann\n3\nannann\nann\n9\n9\n9\n9\nfalse\ntrue\n9\n2\n2\nfalse\nyes\n2'
expect_run tests/ok_text_escapes.beru $'tab\there\nquote " and \\ and ABé\n7'
expect_run tests/ok_declarations.beru $'7\nd!\n1\ntrue\nd!\n1\n1\n4\n10\n-9223372036854775808\n-9223372036854775807'
expect_run tests/ok_read_field.beru $'1\nab\n7\n7\n2\nchanged!\n1\n6\n2\n2\n2\n5\n2\n3\ntrue\nword'
expect_run_limited tests/ok_results_stay_small.beru 2400000 40000
expect_run_limited tests/ok_unused_results_stay_small.beru $'20000\n5000' 8000000
expect_run_limited tests/ok_text_values_stay_small.beru 'round 299999 of 300000' 40000
expect_run tests/ok_handle_references.beru $'true\nline\ntrue'
expect_run tests/ok_error_union.beru $'5\ndivide by zero\n5'
expect_run tests/ok_failed_read_closes.beru $'read error\nclosed'
expect_run tests/ok_zero_byte_input.beru $'before\ninput has a zero byte, which text cannot hold\nafter\ninput has a zero byte, which text cannot hold'
expect_run tests/ok_number_limits.beru $'9223372036854775807\n-9223372036854775808\n-1\n-9223372036854775808\n9223372030926249001\n9223372036854775807\nleft\nright\nlast\n14'
expect_run tests/ok_text_values.beru $'age 30\nann is 30 years\ntrue false\nbob 41\n61\ninside\na30b\n-9223372036854775808\n7\ncost ${age} and $5 and 30\n30\nann is 30'
: > tests/.tmp/unreadable.txt
chmod 000 tests/.tmp/unreadable.txt
expect_run tests/ok_file_exists.beru $'true\ntrue\nfalse'
rm -f tests/.tmp/unreadable.txt
expect_run tests/ok_busy_pipes.beru $'40000\n30000'
expect_run tests/ok_file_handle.beru $'true\ntrue\nline1\ntrue\nmissing ok'
expect_run tests/ok_map.beru $'2\ntrue\n42\ntrue\nfalse\nkey not found\n7'
expect_run tests/pkg_basic "42"
expect_run tests/ok_loops.beru $'12\n4'
expect_run tests/ok_threads_save_refs.beru "0"
expect_run_limited tests/ok_many_tasks.beru $'5000\n200\n7' 8000000
expect_run_limited tests/ok_string_memory.beru $'1000000\n300000\nab!\nchanged!\nc!\ntrue\nv2\noldestoldest\nnewer\nabc?\nmn.\ntoo long: abcd/too long: abcd' 40000
expect_run_limited tests/ok_return_referenced_value.beru "11000000" 40000
expect_run tests/ok_tcp.beru $'true\npong'
expect_run tests/ok_mix_swap_strings.beru $'b2a1'
expect_run tests/ok_mix_swap_lists.beru $'0\n1'
expect_run tests/ok_mix_swap_elements.beru $'bbaa'
expect_run tests/ok_mix_replace_in_loop.beru $'abbbbbabbbbb!'
expect_run tests/ok_mix_push_field_of_same.beru $'aa!'
expect_run tests/ok_mix_map_overwrite_self.beru $'v1\n1'
expect_run tests/ok_mix_map_key_from_value.beru $'true\nfalse'
expect_run tests/ok_mix_map_grow.beru $'500\ntrue\nfalse'
expect_run tests/ok_mix_map_negative_keys.beru $'9'
expect_run tests/ok_mix_map_empty_key.beru $'4'
expect_run tests/ok_mix_nested_struct_replace.beru $'xt\n0'
expect_run tests/ok_mix_early_return_loop.beru $'1\n1\n1\n3'
expect_run tests/ok_mix_defer_order.beru $'4\n3\n5\n2\n1'
expect_run tests/ok_mix_defer_in_loop_continue.beru $'10\n1\n2\n10\n3'
expect_run tests/ok_mix_defer_break.beru $'cd\n1'
expect_run tests/ok_mix_return_defer_changes.beru $'ok'
expect_run tests/ok_mix_error_text_kept.beru $'badbad!\nbadbad!2'
expect_run tests/ok_mix_error_pass_up.beru $'abc'
expect_run tests/ok_mix_error_in_loop.beru $'evodevod'
expect_run tests/ok_mix_handler_break.beru $'4'
expect_run tests/ok_mix_recursion_lists.beru $'1000'
expect_run tests/ok_mix_tree.beru $'22\n3\n0'
expect_run tests/ok_mix_aliased_writes.beru $'abxababx'
expect_run tests/ok_mix_aliased_replace.beru $'nw'
expect_run tests/ok_mix_ref_string_replaced.beru $'cd'
expect_run tests/ok_mix_ref_list_regrown.beru $'999\n0'
expect_run tests/ok_mix_pipe_of_pipes.beru $'7'
expect_run tests/ok_mix_pipe_struct_text.beru $'100\npipe is closed'
expect_run tests/ok_mix_spawn_many_text.beru $'160'
expect_run tests/ok_mix_spawn_struct.beru $'4'
expect_run tests/ok_mix_spawn_name_and_value.beru $'aa'
expect_run tests/ok_mix_big_numbers.beru $'9223372036854775807\n-9223372036854775808\n-4611686018427387904\n-3\n-1'
expect_run tests/ok_mix_shadow_param.beru $'a12\na1'
expect_run tests/ok_mix_shadow_moved.beru $'1\n0'
expect_run tests/ok_mix_condition_text.beru $'3'
expect_run tests/ok_mix_fresh_chains.beru $'w!tt\n2\nw'
expect_run tests/ok_mix_struct_in_call_twice.beru $'mnmn!'
expect_run tests/ok_mix_update_from_old.beru $'m!m\n0'
expect_run tests/ok_mix_utf8.beru $'é漢\n5'
expect_run tests/ok_mix_long_text.beru $'131072'
expect_run tests/ok_mix_compare_text.beru $'true\nfalse\ntrue'
expect_run tests/ok_mix_file_twice_closed.beru $'true\nfalse'
expect_run tests/ok_mix_file_moved_then_read.beru $'true'
expect_run tests/ok_mix_zero_capacity_pipe.beru $'1'
expect_run tests/ok_mix_empty_struct.beru $'2\n1'
expect_run tests/ok_mix_main_recursive.beru $'1'

expect_no_program tests/ok_no_main.beru "tests/ok_no_main.beru: error: a program needs a 'main' function"
expect_no_program tests/pkg_library "tests/pkg_library: error: a program needs a 'main' function"
expect_no_program tests/err_main_inputs.beru "tests/err_main_inputs.beru:1:1: error: 'main' cannot take inputs"

expect_err tests/err_use_after_move.beru "use of moved variable"
expect_err tests/err_moved_in_receiver_struct.beru "use of moved variable 'names'"
expect_err tests/err_two_values_one_line.beru "expected a new line or ';' before 'b'"
expect_err tests/err_number_with_space.beru "expected a new line or ';' before '500'"
expect_err tests/err_comment_never_closed.beru "5:1: parse error: comment is never closed"
expect_err tests/err_unused_comparison.beru "3:5: error: this value is not used"
expect_err tests/err_ignored_write_not.beru "2:5: error: this value is not used"
expect_err tests/err_ignored_write_and.beru "2:5: error: this value is not used"
expect_err tests/err_pipe_holds_itself.beru "2:5: error: a pipe cannot carry a value that can hold the same kind of pipe"
expect_err tests/err_pipes_hold_each_other.beru "error: a pipe cannot carry a value that can hold the same kind of pipe"
expect_err tests/pkg_error_in_second_file "tests/pkg_error_in_second_file/b_helper.beru:2:5: error: return type mismatch"
expect_err tests/err_move_in_loop.beru "'numbers' was moved at line 10 in an earlier round of the loop"
expect_err tests/err_move_before_continue.beru "in an earlier round of the loop"
expect_err tests/err_move_in_one_branch.beru "use of moved variable 'numbers'"
expect_err tests/err_move_before_break.beru "use of moved variable 'numbers'"
expect_err tests/err_defer_after_move.beru "'numbers' was moved at line 18, before this 'defer' runs"
expect_err tests/err_defer_after_return.beru "before this 'defer' runs"
expect_err tests/err_defer_after_spawn.beru "before this 'defer' runs"
expect_err tests/err_defer_before_break.beru "before this 'defer' runs"
expect_err tests/err_defer_saved_reference.beru "before this 'defer' runs"
expect_err tests/err_defer_write_moved_file.beru "'log' was moved at line 15, before this 'defer' runs"
expect_err tests/err_reference_after_move.beru "'reference' refers to 'numbers', which was moved at line 18"
expect_err tests/err_reference_in_struct.beru "'holder' refers to 'numbers', which was moved at line"
expect_err tests/err_reference_from_function.beru "refers to 'numbers', which was moved at line"
expect_err tests/err_reference_in_branch.beru "refers to 'numbers', which was moved at line"
expect_err tests/err_reference_next_round.beru "'first' refers to 'numbers', which was moved at line"
expect_err tests/err_reference_same_call.beru "refers to 'numbers', which was moved at line"
expect_err tests/err_reference_stored_by_function.beru "refers to 'numbers', which was moved at line"
expect_err tests/err_reference_struct_text.beru "'reference' refers to 'person', which was moved at line"
expect_err tests/err_push_after_move.beru "use of moved variable 'numbers'"
expect_err tests/err_print.beru "undefined function 'print'; use 'say'"
expect_err tests/err_own_builtin.beru "tests/err_own_builtin.beru:1:1: error: 'say' is a built-in function; choose another name"
for name in fail read_file write_file append_file file_exists remove_file open_file tcp_listen tcp_connect; do
    printf 'fn %s() {\n}\n' "$name" > "tests/.tmp/own_$name.beru"
    expect_err "tests/.tmp/own_$name.beru" "'$name' is a built-in function; choose another name"
done
expect_err tests/err_missing_return.beru "function 'size' can end without returning a value"
expect_err tests/err_missing_return_loop.beru "can end without returning a value"
expect_err tests/err_missing_return_after_loop.beru "function 'find' can end without returning a value"
expect_err tests/err_missing_return_second.beru "function 'second' can end without returning a value"
expect_err tests/err_move_field.beru "cannot move 'numbers' out of a struct"
expect_err tests/err_return_field.beru "cannot move 'numbers' out of a struct"
expect_err tests/err_move_element.beru "out of a list"
expect_err tests/err_map_get_owned.beru "out of a map"
expect_err tests/err_double_mut_borrow.beru "two 'write' borrows"
expect_err tests/err_mut_and_view_borrow.beru "both 'write' and 'read'"
expect_err tests/err_spawn_borrow.beru "borrowed parameter"
expect_err tests/err_spawn_struct_borrow.beru "borrowed parameter"
expect_err tests/err_pipe_struct_borrow.beru "cannot contain a 'read'/'write' reference"
expect_err tests/err_pipe_of_files.beru "a pipe cannot carry 'file' or 'arena'"
expect_err tests/err_pipe_of_arenas.beru "a pipe cannot carry 'file' or 'arena'"
expect_err tests/err_pipe_of_file_lists.beru "a pipe cannot carry 'file' or 'arena'"
expect_err tests/err_spawn_file_list.beru "cannot pass 'arena' or 'file' into 'spawn'"
expect_err tests/err_mutate_view.beru "read-only 'read' borrow"
expect_err tests/err_unhandled_error.beru "requires 'else <err> { ... }'"
expect_err tests/err_fail_outside_fallible.beru "only be used in a function returning 'T!'"
expect_err tests/err_fallible_in_expr.beru "handled with 'else'"
expect_err tests/err_recursive_struct.beru "cannot contain itself by value"
expect_err tests/err_file_write_immut.beru "immutable 'let' file"
expect_err tests/err_break_outside_loop.beru "outside a loop"
expect_err tests/err_equality_lists.beru "'==' and '!=' cannot compare lists, maps, files or sockets"
expect_err tests/err_equality_maps.beru "'==' and '!=' cannot compare lists, maps, files or sockets"
expect_err tests/err_equality_files.beru "'==' and '!=' cannot compare lists, maps, files or sockets"
expect_err tests/err_equality_sockets.beru "'==' and '!=' cannot compare lists, maps, files or sockets"
expect_err tests/err_equality_list_references.beru "'==' and '!=' cannot compare lists, maps, files or sockets"
expect_err tests/err_equality_structs.beru "incompatible operands for equality check"
expect_err tests/err_equality_mismatch.beru "incompatible operands for equality check"
expect_err tests/err_repeated_field.beru "field 'x' already declared in this struct"
expect_err tests/err_nothing_field.beru "'void' is only for a function that returns nothing"
expect_err tests/err_nothing_input.beru "'void' is only for a function that returns nothing"
expect_err tests/err_nothing_list.beru "'void' is only for a function that returns nothing"
expect_err tests/err_nothing_reference.beru "'void' is only for a function that returns nothing"
expect_err tests/err_bad_escape.beru "invalid escape '\\q' in text"
expect_err tests/err_zero_in_text.beru "text cannot contain a zero byte ('\\0')"
expect_err tests/err_hex_zero_in_text.beru "text cannot contain a zero byte ('\\x')"
expect_err tests/err_bad_hex_escape.beru "invalid escape '\\x' in text"
expect_err tests/err_bad_unicode_escape.beru "invalid escape '\\u' in text"
expect_err tests/err_text_empty_value.beru "2:12: parse error: empty '\${}' in text"
expect_err tests/err_text_two_values.beru "expected '}' after the value in text, got 'b'"
expect_err tests/err_text_list_value.beru "only 'int', 'bool' and 'str' can go inside text"
expect_err tests/err_text_nothing_value.beru "only 'int', 'bool' and 'str' can go inside text"
expect_err tests/err_text_unhandled_value.beru "fallible value must be handled with 'else' before use"
expect_err tests/err_text_moved_value.beru "use of moved variable 'names'"
expect_err tests/err_text_value_position.beru "2:14: error: undefined variable 'missing'"
expect_err tests/err_text_bad_escape_before_value.beru "invalid escape '\\q' in text"
expect_err tests/err_unhandled_method.beru "fallible value must be handled with 'else' before use"
expect_err tests/err_unhandled_element.beru "fallible value must be handled with 'else' before use"
expect_err tests/err_unhandled_if.beru "fallible value must be handled with 'else' before use"
expect_err tests/err_unhandled_while.beru "fallible value must be handled with 'else' before use"
expect_err tests/err_unhandled_index.beru "fallible value must be handled with 'else' before use"
expect_err tests/err_unhandled_argument.beru "fallible value must be handled with 'else' before use"
expect_err tests/err_unhandled_defer.beru "fallible value must be handled with 'else' before use"
expect_err tests/err_unhandled_take.beru "fallible value must be handled with 'else' before printing"
expect_err tests/err_pipe_of_file_struct.beru "a pipe cannot carry 'file' or 'arena'"
expect_err tests/err_spawn_file_struct.beru "cannot pass 'arena' or 'file' into 'spawn'"
expect_err tests/err_pipe_of_file_nested_struct.beru "a pipe cannot carry 'file' or 'arena'"
expect_err tests/err_spawn_file_nested_struct.beru "cannot pass 'arena' or 'file' into 'spawn'"
expect_err tests/err_pipe_of_file_map.beru "a pipe cannot carry 'file' or 'arena'"
expect_err tests/err_spawn_file_map.beru "cannot pass 'arena' or 'file' into 'spawn'"
expect_err tests/err_pipe_of_file_arena_struct.beru "a pipe cannot carry 'file' or 'arena'"
expect_err tests/err_spawn_file_arena_struct.beru "cannot pass 'arena' or 'file' into 'spawn'"
expect_err tests/err_ignored_write_file.beru "the result of 'write_file' must be used"
expect_err tests/err_ignored_append_file.beru "the result of 'append_file' must be used"
expect_err tests/err_ignored_remove_file.beru "the result of 'remove_file' must be used"
expect_err tests/err_ignored_defer.beru "the result of 'remove_file' must be used"
expect_err tests/err_ignored_write.beru "the result of 'write' must be used"
expect_err tests/err_ignored_defer_write.beru "the result of 'write' must be used"
expect_err tests/err_ignored_field_write.beru "the result of 'write' must be used"
expect_err tests/err_ignored_returned_write.beru "the result of 'write' must be used"
expect_err tests/err_ignored_socket_write.beru "the result of 'write' must be used"
expect_err tests/err_index_after_give_away.beru "use of moved variable 'row' (moved at line 5)"
expect_err tests/err_receiver_after_give_away.beru "use of moved variable 'row' (moved at line 9)"
expect_err tests/err_list_after_give_away.beru "use of moved variable 'row' (moved at line 9)"
expect_err tests/err_fail_not_returned.beru "'fail' can only be used as 'return fail(...)'"
expect_err tests/err_moved_twice_on_a_line.beru "'numbers' was moved at line 7, before this 'defer' runs"
expect_err tests/err_field_given_twice.beru "field 'apples' is given twice"
expect_err tests/err_number_too_big.beru "integer literal out of range"
expect_err tests/err_number_too_big_minus.beru "integer literal out of range"
expect_err tests/err_compare_nothing.beru "cannot compare the result of a function that returns nothing"
expect_err tests/err_compare_nothing_methods.beru "cannot compare the result of a function that returns nothing"
expect_err tests/err_compare_with_nothing.beru "cannot compare the result of a function that returns nothing"
expect_err tests/err_read_only_let_field.beru "cannot call 'push' on a list inside immutable 'let' variable 'basket'"
expect_err tests/err_read_only_nested_field.beru "cannot call 'push' on a list inside immutable 'let' variable 'shop'"
expect_err tests/err_read_only_input_field.beru "cannot call 'push' on a list reached through a 'read' reference"
expect_err tests/err_read_only_value_input.beru "cannot call 'push' on a list inside immutable 'let' variable 'basket'"
expect_err tests/err_read_only_element.beru "cannot call 'push' on a list inside immutable 'let' variable 'fixed'"
expect_err tests/err_read_only_call.beru "cannot call 'push' on a list reached through a 'read' reference"
expect_err tests/err_read_only_reference_field.beru "cannot call 'push' on a list reached through a 'read' reference"
expect_err tests/err_read_only_map_set.beru "cannot call 'set' on a map inside immutable 'let' variable 'ages'"
expect_err tests/err_read_only_map_del.beru "cannot call 'del' on a map reached through a 'read' reference"
expect_err tests/err_read_only_file_write.beru "cannot call 'write' on a file reached through a 'read' reference"
expect_err tests/err_read_only_assign_let_field.beru "cannot mutate element of a list inside immutable 'let' variable 'basket'"
expect_err tests/err_read_only_assign_input_field.beru "cannot mutate element of a list reached through a 'read' reference"
expect_err tests/err_read_only_assign_element.beru "cannot mutate element of a list reached through a 'read' reference"
expect_err tests/err_read_only_assign_call.beru "cannot mutate element of a list reached through a 'read' reference"
expect_err tests/err_mix_swap_inner_lists.beru "cannot move an element that owns memory out of a list; use it in place"
expect_err tests/err_mix_tree_into_itself.beru "use of moved variable 't' (moved at line 5)"
expect_err tests/err_mix_list_into_itself_by_ref.beru "cannot use or borrow 't' after moving it in the same call"
expect_err tests/err_mix_send_name_after.beru "use of moved variable 'p' (moved at line 13)"
expect_err tests/err_mix_move_in_branch.beru "use of moved variable 'x' (moved at line 5)"
expect_err tests/err_mix_move_in_loop.beru "'x' was moved at line 7 in an earlier round of the loop"
expect_err tests/err_mix_short_circuit_move.beru "use of moved variable 'x' (moved at line 5)"
expect_err tests/err_mix_fresh_take_owned.beru "cannot move 'people' out of a struct; use it in place or borrow the whole struct"
expect_err tests/err_mix_struct_after_move.beru "use of moved variable 'p' (moved at line 14)"
expect_err tests/err_mix_rebuild_struct_keeping_list.beru "cannot move 'tags' out of a struct; use it in place or borrow the whole struct"

expect_run_err tests/err_gen_stale.beru "use after free: stale reference"
expect_run_err tests/err_pass_stale_reference.beru "use after free: stale reference"
expect_run_err tests/err_rebound_input_stale.beru "use after free: stale reference"
expect_run_err tests/err_main_fails.beru "error: count is negative"
expect_run_err tests/err_negative_list_size.beru "a list or pipe size cannot be negative"
expect_run_err tests/err_negative_pipe_size.beru "a list or pipe size cannot be negative"
expect_run_err tests/err_stale_pipe_send.beru "use after free: stale reference"
expect_run_err tests/err_stale_pipe_take.beru "use after free: stale reference"
expect_run_err tests/err_stale_pipe_close.beru "use after free: stale reference"
expect_run_err tests/err_reference_after_return.beru "use after free: stale reference"
expect_run_err tests/err_reference_after_slot_reuse.beru "use after free: stale reference"
expect_run_err tests/err_stale_equality_left.beru "use after free: stale reference"
expect_run_err tests/err_stale_equality_right.beru "use after free: stale reference"
expect_run_err tests/err_stale_equality_both.beru "use after free: stale reference"
expect_run_err tests/err_stale_pipe_equality.beru "use after free: stale reference"
expect_run_err tests/err_endless_recursion.beru "beru runtime error: out of stack: too many calls inside each other"
expect_run_err tests/err_endless_recursion.beru "before"
expect_run_err tests/err_endless_recursion_in_task.beru "beru runtime error: out of stack: too many calls inside each other"
expect_run_err tests/err_endless_recursion_in_task.beru "before"
if [ -e /dev/full ]; then
    expect_run_err tests/err_lost_file_write.beru "could not write everything to a file"
    expect_run_err tests/err_lost_file_write_at_end.beru "could not write everything to a file"
    expect_run tests/ok_reported_write_failure.beru $'disk full, handled\nfalse\nstill running'
fi
expect_run_err tests/err_list_oob.beru "index out of bounds"
expect_run_err tests/err_file_read_missing.beru "read_file: failed to open file"
expect_run_err tests/err_zero_byte_file.beru "input has a zero byte, which text cannot hold"
expect_run_err tests/err_too_big_add.beru "beru runtime error: number too big: the result does not fit in an int"
expect_run_err tests/err_too_big_subtract.beru "beru runtime error: number too big: the result does not fit in an int"
expect_run_err tests/err_too_big_multiply.beru "beru runtime error: number too big: the result does not fit in an int"
expect_run_err tests/err_too_big_minus.beru "beru runtime error: number too big: the result does not fit in an int"
expect_run_err tests/err_too_big_minus_literal.beru "number too big"
expect_run_err tests/err_send_closed_pipe.beru "cannot send: the pipe is closed"
expect_run_err tests/err_send_pipe_closed_while_waiting.beru "cannot send: the pipe is closed"
expect_run_err tests/err_stuck_take.beru "stuck: every task is waiting on a pipe, and none can go on"
expect_run_err tests/err_stuck_send.beru "stuck: every task is waiting on a pipe, and none can go on"
expect_run_err tests/err_stuck_tasks.beru "stuck: every task is waiting on a pipe, and none can go on"
expect_run_err tests/err_stuck_after_last_task.beru "stuck: every task is waiting on a pipe, and none can go on"
expect_run_err tests/err_div_zero.beru "division by zero"
expect_run_err tests/err_mix_ref_outlives_block.beru "use after free: stale reference"
expect_run_err tests/err_mix_ref_outlives_function.beru "use after free: stale reference"
expect_run_err tests/err_mix_min_div.beru "number too big: the result does not fit in an int"
expect_run_err tests/err_mix_min_mod.beru "beru runtime error: cannot take the remainder of the smallest int by -1"
expect_run_err tests/err_mix_index_negative.beru "index out of bounds"
expect_run_err tests/err_mix_index_huge.beru "index out of bounds"

# Code that is far too long gets an error, not a crash
expect_too_long() {
    local name="$1"
    local start="$2"
    local part="$3"
    local end="$4"
    local message="$5"
    local file="tests/.tmp/too_long.beru"
    local out
    {
        printf 'fn main() {\n%s' "$start"
        printf "%.0s$part" $(seq 100000)
        printf '%s\n}\n' "$end"
    } > "$file"
    out=$("$BIN" check "$file" 2>&1) || true
    if grep -qF "$message" <<< "$out"; then
        echo "PASS too long: $name"
        PASS=$((PASS + 1))
    else
        echo "FAIL too long: $name: expected '$message', got '$out'"
        FAIL=$((FAIL + 1))
    fi
    rm -f "$file"
}
expect_too_long "sum" "say(1" "+1" ")" "expression is too long"
expect_too_long "not" "say(" "!" "true)" "expression is too long"
expect_too_long "index" "say(x" "[0]" ")" "expression is too long"
expect_too_long "list type" "let x = " "[]" "int()" "expression is too long"
expect_too_long "else if" "if false { }" " else if false { }" "" "too many 'else if' branches"
expect_too_long "brackets" "say(" "(" "1)" "maximum nesting depth exceeded"

# A program that the system stops is reported
printf '#!/bin/sh\nkill -9 $$\n' > tests/.tmp/killed_cc
chmod +x tests/.tmp/killed_cc
out=$(CC=tests/.tmp/killed_cc "$BIN" run tests/ok_borrow.beru 2>&1) || true
if grep -qF "stopped by signal 9" <<< "$out"; then
    echo "PASS reports a stopped program"
    PASS=$((PASS + 1))
else
    echo "FAIL reports a stopped program: got '$out'"
    FAIL=$((FAIL + 1))
fi
rm -f tests/.tmp/killed_cc

# Output that cannot be written is an error, not a success
if [ -e /dev/full ]; then
    if out=$("$BIN" run tests/ok_borrow.beru 2>&1 >/dev/full); then
        echo "FAIL output to a full disk: reported success"
        FAIL=$((FAIL + 1))
    elif grep -qF "could not write the program's output" <<< "$out"; then
        echo "PASS output to a full disk"
        PASS=$((PASS + 1))
    else
        echo "FAIL output to a full disk: got '$out'"
        FAIL=$((FAIL + 1))
    fi
fi

# The runtime comes from next to the compiler, never from the current folder
planted="tests/.tmp/planted"
mkdir -p "$planted/runtime" "$planted/bin"
echo '#error the runtime of the current folder was used' > "$planted/runtime/beru_rt.c"
ln -sf "$PWD/beru" "$planted/bin/beru"
for folder in "$PWD" "$PWD/$planted/bin"; do
    if out=$(cd "$planted" && PATH="$folder:$PATH" beru run ../../ok_borrow.beru 2>&1); then
        echo "PASS runtime folder"
        PASS=$((PASS + 1))
    else
        echo "FAIL runtime folder with $folder in PATH: $out"
        FAIL=$((FAIL + 1))
    fi
done
rm -rf "$planted"

# Runtime generational pool unit tests
if cc -std=c11 -Wall -Wextra -Werror -Wpedantic -O2 -g tests/test_gen_pool.c runtime/beru_rt.c -pthread -o tests/.tmp/test_gen_pool; then
    if tests/.tmp/test_gen_pool basic >/dev/null; then
        echo "PASS rt basic"
        PASS=$((PASS + 1))
    else
        echo "FAIL rt basic"
        FAIL=$((FAIL + 1))
    fi
    for t in stale_deref stale_after_reuse double_free; do
        if tests/.tmp/test_gen_pool "$t" >/dev/null 2>&1; then
            echo "FAIL rt $t: expected non-zero exit"
            FAIL=$((FAIL + 1))
        else
            echo "PASS rt $t"
            PASS=$((PASS + 1))
        fi
    done
    rm -f tests/.tmp/test_gen_pool
else
    echo "FAIL rt compile test_gen_pool.c"
    FAIL=$((FAIL + 1))
fi

# A time limit, so a helper that fails to connect fails the test instead of leaving accept waiting forever.
if out=$(cc -std=c11 -Wall -Wextra -Werror -Wpedantic -O2 -g tests/test_interrupted.c runtime/beru_rt.c -pthread \
        -o tests/.tmp/test_interrupted 2>&1 && timeout 30 tests/.tmp/test_interrupted 2>&1); then
    echo "PASS rt interrupted network calls"
    PASS=$((PASS + 1))
else
    echo "FAIL rt interrupted network calls: $out"
    FAIL=$((FAIL + 1))
fi
rm -f tests/.tmp/test_interrupted

if out=$(cc -std=c11 -Wall -Wextra -Werror -Wpedantic -O2 -g tests/test_zero_byte.c runtime/beru_rt.c -pthread \
        -o tests/.tmp/test_zero_byte 2>&1 && tests/.tmp/test_zero_byte 2>&1); then
    echo "PASS rt zero byte in text"
    PASS=$((PASS + 1))
else
    echo "FAIL rt zero byte in text: $out"
    FAIL=$((FAIL + 1))
fi
rm -f tests/.tmp/test_zero_byte

# A file named beru_rt.h in the temporary folder must never reach a build.
# The test plants one in a private /tmp, so other builds on the machine never see it.
if unshare -rm true 2>/dev/null; then
    if out=$(unshare -rm sh -c 'mount -t tmpfs tmpfs /tmp &&
            printf "#error planted header was used\n" > /tmp/beru_rt.h &&
            TMPDIR=/tmp "$1" run "$2"' sh "$PWD/$BIN" "$PWD/tests/ok_own_print.beru" 2>&1 </dev/null) &&
            [ "$out" = $'hello\nhello\n42\ntrue' ]; then
        echo "PASS build ignores a planted runtime header"
        PASS=$((PASS + 1))
    else
        echo "FAIL build ignores a planted runtime header: $out"
        FAIL=$((FAIL + 1))
    fi
else
    echo "SKIP build ignores a planted runtime header: no private /tmp on this machine"
fi

# Generated C and the program 'run' builds go in TMPDIR when it is set. /tmp is made
# read-only in a private mount, so a build that still used it would fail.
if unshare -rm true 2>/dev/null; then
    own_tmp="$PWD/tests/.tmp/own_tmp"
    mkdir -p "$own_tmp"
    if out=$(unshare -rm sh -c 'mount -t tmpfs -o ro tmpfs /tmp &&
            TMPDIR="$1" "$2" run "$3"' sh "$own_tmp" "$PWD/$BIN" "$PWD/tests/ok_own_print.beru" 2>&1 </dev/null) &&
            [ "$out" = $'hello\nhello\n42\ntrue' ] && [ -z "$(ls -A "$own_tmp")" ]; then
        echo "PASS run builds in TMPDIR and cleans up"
        PASS=$((PASS + 1))
    else
        echo "FAIL run builds in TMPDIR and cleans up: $out $(ls -A "$own_tmp")"
        FAIL=$((FAIL + 1))
    fi
    rm -rf "$own_tmp"
else
    echo "SKIP run builds in TMPDIR: no private /tmp on this machine"
fi

if out=$(TMPDIR="$PWD/tests/.tmp/no_such_folder" "$BIN" run tests/ok_own_print.beru 2>&1); then
    echo "FAIL a missing TMPDIR folder is reported: the program ran"
    FAIL=$((FAIL + 1))
elif echo "$out" | grep -qF "cannot create temp folder in $PWD/tests/.tmp/no_such_folder"; then
    echo "PASS a missing TMPDIR folder is reported"
    PASS=$((PASS + 1))
else
    echo "FAIL a missing TMPDIR folder is reported: $out"
    FAIL=$((FAIL + 1))
fi

long_tmp="$PWD/$(printf 'x%.0s' $(seq 1 5000))"
if out=$(TMPDIR="$long_tmp" "$BIN" run tests/ok_own_print.beru 2>&1); then
    echo "FAIL a TMPDIR too long is reported: the program ran"
    FAIL=$((FAIL + 1))
elif echo "$out" | grep -qF "TMPDIR is too long"; then
    echo "PASS a TMPDIR too long is reported"
    PASS=$((PASS + 1))
else
    echo "FAIL a TMPDIR too long is reported: $(head -c 300 <<< "$out")"
    FAIL=$((FAIL + 1))
fi

# clang nests brackets 256 deep by default and crashes on long chains with the normal stack.
if command -v clang > /dev/null; then
    if out=$(CC=clang "$BIN" run tests/ok_long_chains.beru 2>&1) && [ "$out" = $'300\n300\n299' ]; then
        echo "PASS clang builds long chains"
        PASS=$((PASS + 1))
    else
        echo "FAIL clang builds long chains: $(head -c 300 <<< "$out")"
        FAIL=$((FAIL + 1))
    fi
else
    echo "SKIP clang builds long chains: clang is not installed"
fi

# A word the command does not take is an error, not ignored.
if out=$("$BIN" check tests/ok_own_print.beru extra 2>&1); then
    echo "FAIL extra argument: accepted"
    FAIL=$((FAIL + 1))
elif [[ "$out" == *"unexpected argument 'extra'"* ]]; then
    echo "PASS extra argument is refused"
    PASS=$((PASS + 1))
else
    echo "FAIL extra argument: $out"
    FAIL=$((FAIL + 1))
fi

# Building onto a source file must stop before anything is written.
expect_source_kept() {
    local label="$1" source="$2"
    shift 2
    local before out
    before=$(cksum < "$source")
    if out=$("$BIN" build "$@" 2>&1); then
        echo "FAIL build $label: built over the source"
        FAIL=$((FAIL + 1))
    elif [[ "$out" == *"would overwrite the source file"* ]] && [ "$(cksum < "$source")" = "$before" ]; then
        echo "PASS build $label"
        PASS=$((PASS + 1))
    else
        echo "FAIL build $label: $out"
        FAIL=$((FAIL + 1))
    fi
}
rm -rf tests/.tmp/own_output
mkdir -p tests/.tmp/own_output/folder
cp tests/ok_own_print.beru tests/.tmp/own_output/app.beru
cp tests/ok_own_print.beru tests/.tmp/own_output/folder/app.beru
ln tests/.tmp/own_output/app.beru tests/.tmp/own_output/linked.beru
expect_source_kept "refuses -o naming the source" tests/.tmp/own_output/app.beru \
    tests/.tmp/own_output/app.beru -o tests/.tmp/own_output/app.beru
expect_source_kept "refuses -o naming the source by another path" tests/.tmp/own_output/app.beru \
    tests/.tmp/own_output/app.beru -o tests/.tmp/own_output/../own_output/app.beru
expect_source_kept "refuses -o naming a hard link to the source" tests/.tmp/own_output/app.beru \
    tests/.tmp/own_output/app.beru -o tests/.tmp/own_output/linked.beru
expect_source_kept "refuses -o naming a file of the folder" tests/.tmp/own_output/folder/app.beru \
    tests/.tmp/own_output/folder -o tests/.tmp/own_output/folder/app.beru
rm -rf tests/.tmp/own_output

echo "---"
echo "Passed: $PASS  Failed: $FAIL"
[ "$FAIL" -eq 0 ]
