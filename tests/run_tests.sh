#!/usr/bin/env bash
set -euo pipefail

BIN="./arsenal"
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

expect_run tests/ok_own_print.ars $'hello\nhello\n42\ntrue'
expect_run tests/ok_borrow.ars $'42\ndone'
expect_run tests/ok_pipe_spawn.ars $'7\n4096'
expect_run tests/ok_pipe_inputs.ars $'1\n2\n3\n4\n5\n1\n6'
expect_run tests/ok_returned_fields.ars $'7\nabcd\n5\n9\n1\n7\n5\n7\nabcd\n7\n3\ndone'
expect_run tests/ok_eval_order_calls.ars $'20\n20\n0\n7\n0\ntrue\ntrue\n7\n0\n35'
expect_run tests/ok_rebound_input.ars $'2\n11\n12\n2\n12\n3\n0'
expect_run tests/ok_assign_into_returned.ars $'1\ndone'
expect_run tests/ok_statements_on_one_line.ars $'3\n1\nless\n2'
expect_run tests/ok_main_succeeds.ars $'works'
expect_run tests/ok_main_returns_owned.ars $'1'
expect_run tests/ok_long_chains.ars $'300\n300\n299'
expect_run tests/ok_request_reply_pipes.ars $'4\ndone'
expect_run tests/ok_gen_ref.ars $'10\n10\n10'
expect_run tests/ok_list.ars $'3\n25\n65'
expect_run tests/ok_move_list.ars $'20\n15\n123'
expect_run tests/ok_struct_owns_list.ars "42"
expect_run tests/ok_struct_owns_pipe.ars "5"
expect_run tests/ok_struct_cleanup.ars $'2\n6\n3\n4\nitems\n4\n0\n2\n9\nno store'
expect_run tests/ok_references_everywhere.ars $'30\n7\n7\ntrue'
expect_run tests/ok_long_names.ars $'6\n5\nab'
expect_run tests/ok_defer_gives_away.ars $'1\n1'
expect_run tests/ok_use_then_give_away.ars $'true\ntrue\n33\n34\n1\n1\n0\n1'
expect_run tests/ok_struct_closes_files.ars "300"
expect_run tests/ok_struct_into_container.ars $'1\ntrue\n3\n4'
expect_run tests/ok_container_cleanup.ars "300"
expect_run tests/ok_closed_pipe_struct.ars $'true\npipe is closed\ntrue'
expect_run tests/ok_closed_pipe_fields.ars $'0\nint: pipe is closed\nbool: pipe is closed\nef\nstr: pipe is closed\nlist: pipe is closed\nmap: pipe is closed\nsock: pipe is closed\npipe: pipe is closed\nstruct: pipe is closed\n21\ncd\nowning struct: pipe is closed\nwhile waiting: pipe is closed'
expect_run tests/ok_eval_order.ars $'2\n7\n7\n7\n1\n2\n7\n5'
expect_run tests/ok_eval_order_refs.ars $'2\n2\na-ba\ntrue\n3\ntrue\n18\n4\n7\nab'
expect_fast_check tests/ok_nested_loops.ars
expect_run tests/ok_move_paths.ars $'3\n12\n1\n21\n5\n1\n1\n1\n1\n1'
expect_run tests/ok_reference_paths.ars $'1\n1\n12\n1\n2\nbefore\n1\n7\n8\n8\n1\n1\n2\n1\n9\n1\n1\n1\n1'
expect_run tests/ok_pipe_shared_field.ars $'5\n6'
expect_run tests/ok_copy_plain_struct.ars $'2\na'
expect_run tests/ok_gen_list_ref.ars $'2\n22'
expect_run tests/ok_str.ars $'hello world\n11\ntrue\ntrue\ntrue'
expect_run tests/ok_return_owned.ars $'true\n5\nline'
expect_run tests/ok_owned_in_place.ars $'43\ntrue\nhi\n7\nping'
expect_run tests/ok_same_names.ars $'6\ntext\n11\n2\n1\n3\n2\n3\ninner\n8\n7\n6\n4\n9'
expect_run tests/ok_same_names_defer.ars $'7\n2\nouter\n1\nfour\n3\ninner\nouter error'
expect_run tests/ok_same_names_references.ars $'2\n1'
expect_run tests/ok_same_names_closes_files.ars "300"
expect_run tests/ok_file_io.ars $'true\ntrue\ntrue\ntrue\n11\ntrue\nfalse'
expect_run tests/ok_sec_fixes.ars $'a??/b\n5\ntrue\ntrue\n2'
expect_run tests/ok_list_of_lists.ars $'190\n106\nab\n7\n8\ntrue\n1\n9'
expect_run tests/ok_list_closes_files.ars "200"
expect_run tests/ok_pipe_of_lists.ars $'499500\ntrue\nhello\npipe is closed'
expect_run tests/ok_pass_saved_reference.ars $'1\n2\n2\n2\n2\n33\n6\n2\n3'
expect_run tests/ok_save_input_reference.ars $'3\n4\n8\n1\n6\n1\ntrue\nab\n2\ncd\nabcd\n2\nef\n8'
expect_run tests/ok_reference_in_handler.ars $'5\n3\nbad!\n4\n4\nbad!\n4\nbad!'
expect_run tests/ok_pipe_references.ars $'3\n3\n4\n11\n6\n7\n8\n20000\n9\npipe is closed\nab\n11\n12\npipe is closed'
expect_run tests/ok_call_on_returned_reference.ars $'4\n5\n1\npipe is closed'
expect_run tests/ok_reference_equality.ars $'true\nfalse\ntrue\nfalse\ntrue\ntrue\nfalse\ntrue\nfalse\ntrue\ntrue\nfalse\ntrue\ntrue\nfalse\ntrue\nfalse\ntrue\ntrue\nfalse\ntrue\ntrue\ntrue\ntrue\ntrue\ntrue'
expect_run tests/ok_pipe_equality.ars $'true\nfalse\ntrue\ntrue\nfalse\ntrue\nfalse\ntrue'
expect_run tests/ok_change_through_paths.ars $'2\n5\ntrue\n4\n3\n9'
expect_run tests/ok_methods_on_results.ars $'2\n5\n0\n2\n4\n2\n5\n2\n2\n1\ntrue\nfalse\n1\n0\n30\nannie!\nann\n3\nannann\nann\n9\n9\n9\n9\nfalse\ntrue\n9\n2\n2\nfalse\nyes\n2'
expect_run tests/ok_text_escapes.ars $'tab\there\nquote " and \\ and ABé\n7'
expect_run tests/ok_declarations.ars $'7\nd!\n1\ntrue\nd!\n1\n1\n4\n10\n-9223372036854775808\n-9223372036854775807'
expect_run tests/ok_read_field.ars $'1\nab\n7\n7\n2\nchanged!\n1\n6\n2\n2\n2\n5\n2\n3\ntrue\nword'
expect_run_limited tests/ok_results_stay_small.ars 2400000 40000
expect_run_limited tests/ok_unused_results_stay_small.ars $'20000\n5000' 8000000
expect_run tests/ok_handle_references.ars $'true\nline\ntrue'
expect_run tests/ok_error_union.ars $'5\ndivide by zero\n5'
expect_run tests/ok_failed_read_closes.ars $'read error\nclosed'
expect_run tests/ok_zero_byte_input.ars $'before\ninput has a zero byte, which text cannot hold\nafter\ninput has a zero byte, which text cannot hold'
expect_run tests/ok_number_limits.ars $'9223372036854775807\n-9223372036854775808\n-1\n-9223372036854775808\n9223372030926249001\n9223372036854775807\nleft\nright\nlast\n14'
: > tests/.tmp/unreadable.txt
chmod 000 tests/.tmp/unreadable.txt
expect_run tests/ok_file_exists.ars $'true\ntrue\nfalse'
rm -f tests/.tmp/unreadable.txt
expect_run tests/ok_busy_pipes.ars $'40000\n30000'
expect_run tests/ok_file_handle.ars $'true\ntrue\nline1\ntrue\nmissing ok'
expect_run tests/ok_map.ars $'2\ntrue\n42\ntrue\nfalse\nkey not found\n7'
expect_run tests/pkg_basic "42"
expect_run tests/ok_loops.ars $'12\n4'
expect_run tests/ok_threads_save_refs.ars "0"
expect_run_limited tests/ok_many_tasks.ars $'5000\n200\n7' 8000000
expect_run_limited tests/ok_string_memory.ars $'1000000\n300000\nab!\nchanged!\nc!\ntrue\nv2\noldestoldest\nnewer\nabc?\nmn.\ntoo long: abcd/too long: abcd' 40000
expect_run_limited tests/ok_return_referenced_value.ars "11000000" 40000
expect_run tests/ok_tcp.ars $'true\npong'
expect_run tests/ok_mix_swap_strings.ars $'b2a1'
expect_run tests/ok_mix_swap_lists.ars $'0\n1'
expect_run tests/ok_mix_swap_elements.ars $'bbaa'
expect_run tests/ok_mix_replace_in_loop.ars $'abbbbbabbbbb!'
expect_run tests/ok_mix_push_field_of_same.ars $'aa!'
expect_run tests/ok_mix_map_overwrite_self.ars $'v1\n1'
expect_run tests/ok_mix_map_key_from_value.ars $'true\nfalse'
expect_run tests/ok_mix_map_grow.ars $'500\ntrue\nfalse'
expect_run tests/ok_mix_map_negative_keys.ars $'9'
expect_run tests/ok_mix_map_empty_key.ars $'4'
expect_run tests/ok_mix_nested_struct_replace.ars $'xt\n0'
expect_run tests/ok_mix_early_return_loop.ars $'1\n1\n1\n3'
expect_run tests/ok_mix_defer_order.ars $'4\n3\n5\n2\n1'
expect_run tests/ok_mix_defer_in_loop_continue.ars $'10\n1\n2\n10\n3'
expect_run tests/ok_mix_defer_break.ars $'cd\n1'
expect_run tests/ok_mix_return_defer_changes.ars $'ok'
expect_run tests/ok_mix_error_text_kept.ars $'badbad!\nbadbad!2'
expect_run tests/ok_mix_error_pass_up.ars $'abc'
expect_run tests/ok_mix_error_in_loop.ars $'evodevod'
expect_run tests/ok_mix_handler_break.ars $'4'
expect_run tests/ok_mix_recursion_lists.ars $'1000'
expect_run tests/ok_mix_tree.ars $'22\n3\n0'
expect_run tests/ok_mix_aliased_writes.ars $'abxababx'
expect_run tests/ok_mix_aliased_replace.ars $'nw'
expect_run tests/ok_mix_ref_string_replaced.ars $'cd'
expect_run tests/ok_mix_ref_list_regrown.ars $'999\n0'
expect_run tests/ok_mix_pipe_of_pipes.ars $'7'
expect_run tests/ok_mix_pipe_struct_text.ars $'100\npipe is closed'
expect_run tests/ok_mix_spawn_many_text.ars $'160'
expect_run tests/ok_mix_spawn_struct.ars $'4'
expect_run tests/ok_mix_spawn_name_and_value.ars $'aa'
expect_run tests/ok_mix_big_numbers.ars $'9223372036854775807\n-9223372036854775808\n-4611686018427387904\n-3\n-1'
expect_run tests/ok_mix_shadow_param.ars $'a12\na1'
expect_run tests/ok_mix_shadow_moved.ars $'1\n0'
expect_run tests/ok_mix_condition_text.ars $'3'
expect_run tests/ok_mix_fresh_chains.ars $'w!tt\n2\nw'
expect_run tests/ok_mix_struct_in_call_twice.ars $'mnmn!'
expect_run tests/ok_mix_update_from_old.ars $'m!m\n0'
expect_run tests/ok_mix_utf8.ars $'é漢\n5'
expect_run tests/ok_mix_long_text.ars $'131072'
expect_run tests/ok_mix_compare_text.ars $'true\nfalse\ntrue'
expect_run tests/ok_mix_file_twice_closed.ars $'true\nfalse'
expect_run tests/ok_mix_file_moved_then_read.ars $'true'
expect_run tests/ok_mix_zero_capacity_pipe.ars $'1'
expect_run tests/ok_mix_empty_struct.ars $'2\n1'
expect_run tests/ok_mix_main_recursive.ars $'1'

expect_no_program tests/ok_no_main.ars "tests/ok_no_main.ars: error: a program needs a 'main' function"
expect_no_program tests/pkg_library "tests/pkg_library: error: a program needs a 'main' function"
expect_no_program tests/err_main_inputs.ars "tests/err_main_inputs.ars:1:1: error: 'main' cannot take inputs"

expect_err tests/err_use_after_move.ars "use of moved variable"
expect_err tests/err_moved_in_receiver_struct.ars "use of moved variable 'names'"
expect_err tests/err_two_values_one_line.ars "expected a new line or ';' before 'b'"
expect_err tests/err_number_with_space.ars "expected a new line or ';' before '500'"
expect_err tests/err_comment_never_closed.ars "5:1: parse error: comment is never closed"
expect_err tests/err_unused_comparison.ars "3:5: error: this value is not used"
expect_err tests/err_ignored_write_not.ars "2:5: error: this value is not used"
expect_err tests/err_ignored_write_and.ars "2:5: error: this value is not used"
expect_err tests/err_pipe_holds_itself.ars "2:5: error: a pipe cannot carry a value that can hold the same kind of pipe"
expect_err tests/err_pipes_hold_each_other.ars "error: a pipe cannot carry a value that can hold the same kind of pipe"
expect_err tests/pkg_error_in_second_file "tests/pkg_error_in_second_file/b_helper.ars:2:5: error: return type mismatch"
expect_err tests/err_move_in_loop.ars "'numbers' was moved at line 10 in an earlier round of the loop"
expect_err tests/err_move_before_continue.ars "in an earlier round of the loop"
expect_err tests/err_move_in_one_branch.ars "use of moved variable 'numbers'"
expect_err tests/err_move_before_break.ars "use of moved variable 'numbers'"
expect_err tests/err_defer_after_move.ars "'numbers' was moved at line 18, before this 'defer' runs"
expect_err tests/err_defer_after_return.ars "before this 'defer' runs"
expect_err tests/err_defer_after_spawn.ars "before this 'defer' runs"
expect_err tests/err_defer_before_break.ars "before this 'defer' runs"
expect_err tests/err_defer_saved_reference.ars "before this 'defer' runs"
expect_err tests/err_defer_write_moved_file.ars "'log' was moved at line 15, before this 'defer' runs"
expect_err tests/err_reference_after_move.ars "'reference' refers to 'numbers', which was moved at line 18"
expect_err tests/err_reference_in_struct.ars "'holder' refers to 'numbers', which was moved at line"
expect_err tests/err_reference_from_function.ars "refers to 'numbers', which was moved at line"
expect_err tests/err_reference_in_branch.ars "refers to 'numbers', which was moved at line"
expect_err tests/err_reference_next_round.ars "'first' refers to 'numbers', which was moved at line"
expect_err tests/err_reference_same_call.ars "refers to 'numbers', which was moved at line"
expect_err tests/err_reference_stored_by_function.ars "refers to 'numbers', which was moved at line"
expect_err tests/err_reference_struct_text.ars "'reference' refers to 'person', which was moved at line"
expect_err tests/err_push_after_move.ars "use of moved variable 'numbers'"
expect_err tests/err_print.ars "undefined function 'print'; use 'say'"
expect_err tests/err_own_builtin.ars "tests/err_own_builtin.ars:1:1: error: 'say' is a built-in function; choose another name"
for name in fail read_file write_file append_file file_exists remove_file open_file tcp_listen tcp_connect; do
    printf 'fn %s() {\n}\n' "$name" > "tests/.tmp/own_$name.ars"
    expect_err "tests/.tmp/own_$name.ars" "'$name' is a built-in function; choose another name"
done
expect_err tests/err_missing_return.ars "function 'size' can end without returning a value"
expect_err tests/err_missing_return_loop.ars "can end without returning a value"
expect_err tests/err_missing_return_after_loop.ars "function 'find' can end without returning a value"
expect_err tests/err_missing_return_second.ars "function 'second' can end without returning a value"
expect_err tests/err_move_field.ars "cannot move 'numbers' out of a struct"
expect_err tests/err_return_field.ars "cannot move 'numbers' out of a struct"
expect_err tests/err_move_element.ars "out of a list"
expect_err tests/err_map_get_owned.ars "out of a map"
expect_err tests/err_double_mut_borrow.ars "two 'write' borrows"
expect_err tests/err_mut_and_view_borrow.ars "both 'write' and 'read'"
expect_err tests/err_spawn_borrow.ars "borrowed parameter"
expect_err tests/err_spawn_struct_borrow.ars "borrowed parameter"
expect_err tests/err_pipe_struct_borrow.ars "cannot contain a 'read'/'write' reference"
expect_err tests/err_pipe_of_files.ars "a pipe cannot carry 'file' or 'arena'"
expect_err tests/err_pipe_of_arenas.ars "a pipe cannot carry 'file' or 'arena'"
expect_err tests/err_pipe_of_file_lists.ars "a pipe cannot carry 'file' or 'arena'"
expect_err tests/err_spawn_file_list.ars "cannot pass 'arena' or 'file' into 'spawn'"
expect_err tests/err_mutate_view.ars "read-only 'read' borrow"
expect_err tests/err_unhandled_error.ars "requires 'else <err> { ... }'"
expect_err tests/err_fail_outside_fallible.ars "only be used in a function returning 'T!'"
expect_err tests/err_fallible_in_expr.ars "handled with 'else'"
expect_err tests/err_recursive_struct.ars "cannot contain itself by value"
expect_err tests/err_file_write_immut.ars "immutable 'let' file"
expect_err tests/err_break_outside_loop.ars "outside a loop"
expect_err tests/err_equality_lists.ars "'==' and '!=' cannot compare lists, maps, files or sockets"
expect_err tests/err_equality_maps.ars "'==' and '!=' cannot compare lists, maps, files or sockets"
expect_err tests/err_equality_files.ars "'==' and '!=' cannot compare lists, maps, files or sockets"
expect_err tests/err_equality_sockets.ars "'==' and '!=' cannot compare lists, maps, files or sockets"
expect_err tests/err_equality_list_references.ars "'==' and '!=' cannot compare lists, maps, files or sockets"
expect_err tests/err_equality_structs.ars "incompatible operands for equality check"
expect_err tests/err_equality_mismatch.ars "incompatible operands for equality check"
expect_err tests/err_repeated_field.ars "field 'x' already declared in this struct"
expect_err tests/err_nothing_field.ars "'void' is only for a function that returns nothing"
expect_err tests/err_nothing_input.ars "'void' is only for a function that returns nothing"
expect_err tests/err_nothing_list.ars "'void' is only for a function that returns nothing"
expect_err tests/err_nothing_reference.ars "'void' is only for a function that returns nothing"
expect_err tests/err_bad_escape.ars "invalid escape '\\q' in text"
expect_err tests/err_zero_in_text.ars "text cannot contain a zero byte ('\\0')"
expect_err tests/err_hex_zero_in_text.ars "text cannot contain a zero byte ('\\x')"
expect_err tests/err_bad_hex_escape.ars "invalid escape '\\x' in text"
expect_err tests/err_bad_unicode_escape.ars "invalid escape '\\u' in text"
expect_err tests/err_unhandled_method.ars "fallible value must be handled with 'else' before use"
expect_err tests/err_unhandled_element.ars "fallible value must be handled with 'else' before use"
expect_err tests/err_unhandled_if.ars "fallible value must be handled with 'else' before use"
expect_err tests/err_unhandled_while.ars "fallible value must be handled with 'else' before use"
expect_err tests/err_unhandled_index.ars "fallible value must be handled with 'else' before use"
expect_err tests/err_unhandled_argument.ars "fallible value must be handled with 'else' before use"
expect_err tests/err_unhandled_defer.ars "fallible value must be handled with 'else' before use"
expect_err tests/err_unhandled_take.ars "fallible value must be handled with 'else' before printing"
expect_err tests/err_pipe_of_file_struct.ars "a pipe cannot carry 'file' or 'arena'"
expect_err tests/err_spawn_file_struct.ars "cannot pass 'arena' or 'file' into 'spawn'"
expect_err tests/err_pipe_of_file_nested_struct.ars "a pipe cannot carry 'file' or 'arena'"
expect_err tests/err_spawn_file_nested_struct.ars "cannot pass 'arena' or 'file' into 'spawn'"
expect_err tests/err_pipe_of_file_map.ars "a pipe cannot carry 'file' or 'arena'"
expect_err tests/err_spawn_file_map.ars "cannot pass 'arena' or 'file' into 'spawn'"
expect_err tests/err_pipe_of_file_arena_struct.ars "a pipe cannot carry 'file' or 'arena'"
expect_err tests/err_spawn_file_arena_struct.ars "cannot pass 'arena' or 'file' into 'spawn'"
expect_err tests/err_ignored_write_file.ars "the result of 'write_file' must be used"
expect_err tests/err_ignored_append_file.ars "the result of 'append_file' must be used"
expect_err tests/err_ignored_remove_file.ars "the result of 'remove_file' must be used"
expect_err tests/err_ignored_defer.ars "the result of 'remove_file' must be used"
expect_err tests/err_ignored_write.ars "the result of 'write' must be used"
expect_err tests/err_ignored_defer_write.ars "the result of 'write' must be used"
expect_err tests/err_ignored_field_write.ars "the result of 'write' must be used"
expect_err tests/err_ignored_returned_write.ars "the result of 'write' must be used"
expect_err tests/err_ignored_socket_write.ars "the result of 'write' must be used"
expect_err tests/err_index_after_give_away.ars "use of moved variable 'row' (moved at line 5)"
expect_err tests/err_receiver_after_give_away.ars "use of moved variable 'row' (moved at line 9)"
expect_err tests/err_list_after_give_away.ars "use of moved variable 'row' (moved at line 9)"
expect_err tests/err_fail_not_returned.ars "'fail' can only be used as 'return fail(...)'"
expect_err tests/err_moved_twice_on_a_line.ars "'numbers' was moved at line 7, before this 'defer' runs"
expect_err tests/err_field_given_twice.ars "field 'apples' is given twice"
expect_err tests/err_number_too_big.ars "integer literal out of range"
expect_err tests/err_number_too_big_minus.ars "integer literal out of range"
expect_err tests/err_compare_nothing.ars "cannot compare the result of a function that returns nothing"
expect_err tests/err_compare_nothing_methods.ars "cannot compare the result of a function that returns nothing"
expect_err tests/err_compare_with_nothing.ars "cannot compare the result of a function that returns nothing"
expect_err tests/err_read_only_let_field.ars "cannot call 'push' on a list inside immutable 'let' variable 'basket'"
expect_err tests/err_read_only_nested_field.ars "cannot call 'push' on a list inside immutable 'let' variable 'shop'"
expect_err tests/err_read_only_input_field.ars "cannot call 'push' on a list reached through a 'read' reference"
expect_err tests/err_read_only_value_input.ars "cannot call 'push' on a list inside immutable 'let' variable 'basket'"
expect_err tests/err_read_only_element.ars "cannot call 'push' on a list inside immutable 'let' variable 'fixed'"
expect_err tests/err_read_only_call.ars "cannot call 'push' on a list reached through a 'read' reference"
expect_err tests/err_read_only_reference_field.ars "cannot call 'push' on a list reached through a 'read' reference"
expect_err tests/err_read_only_map_set.ars "cannot call 'set' on a map inside immutable 'let' variable 'ages'"
expect_err tests/err_read_only_map_del.ars "cannot call 'del' on a map reached through a 'read' reference"
expect_err tests/err_read_only_file_write.ars "cannot call 'write' on a file reached through a 'read' reference"
expect_err tests/err_read_only_assign_let_field.ars "cannot mutate element of a list inside immutable 'let' variable 'basket'"
expect_err tests/err_read_only_assign_input_field.ars "cannot mutate element of a list reached through a 'read' reference"
expect_err tests/err_read_only_assign_element.ars "cannot mutate element of a list reached through a 'read' reference"
expect_err tests/err_read_only_assign_call.ars "cannot mutate element of a list reached through a 'read' reference"
expect_err tests/err_mix_swap_inner_lists.ars "cannot move an element that owns memory out of a list; use it in place"
expect_err tests/err_mix_tree_into_itself.ars "use of moved variable 't' (moved at line 5)"
expect_err tests/err_mix_list_into_itself_by_ref.ars "cannot use or borrow 't' after moving it in the same call"
expect_err tests/err_mix_send_name_after.ars "use of moved variable 'p' (moved at line 13)"
expect_err tests/err_mix_move_in_branch.ars "use of moved variable 'x' (moved at line 5)"
expect_err tests/err_mix_move_in_loop.ars "'x' was moved at line 7 in an earlier round of the loop"
expect_err tests/err_mix_short_circuit_move.ars "use of moved variable 'x' (moved at line 5)"
expect_err tests/err_mix_fresh_take_owned.ars "cannot move 'people' out of a struct; use it in place or borrow the whole struct"
expect_err tests/err_mix_struct_after_move.ars "use of moved variable 'p' (moved at line 14)"
expect_err tests/err_mix_rebuild_struct_keeping_list.ars "cannot move 'tags' out of a struct; use it in place or borrow the whole struct"

expect_run_err tests/err_gen_stale.ars "use after free: stale reference"
expect_run_err tests/err_pass_stale_reference.ars "use after free: stale reference"
expect_run_err tests/err_rebound_input_stale.ars "use after free: stale reference"
expect_run_err tests/err_main_fails.ars "error: count is negative"
expect_run_err tests/err_negative_list_size.ars "a list or pipe size cannot be negative"
expect_run_err tests/err_negative_pipe_size.ars "a list or pipe size cannot be negative"
expect_run_err tests/err_stale_pipe_send.ars "use after free: stale reference"
expect_run_err tests/err_stale_pipe_take.ars "use after free: stale reference"
expect_run_err tests/err_stale_pipe_close.ars "use after free: stale reference"
expect_run_err tests/err_reference_after_return.ars "use after free: stale reference"
expect_run_err tests/err_reference_after_slot_reuse.ars "use after free: stale reference"
expect_run_err tests/err_stale_equality_left.ars "use after free: stale reference"
expect_run_err tests/err_stale_equality_right.ars "use after free: stale reference"
expect_run_err tests/err_stale_equality_both.ars "use after free: stale reference"
expect_run_err tests/err_stale_pipe_equality.ars "use after free: stale reference"
expect_run_err tests/err_endless_recursion.ars "arsenal runtime error: out of stack: too many calls inside each other"
expect_run_err tests/err_endless_recursion.ars "before"
expect_run_err tests/err_endless_recursion_in_task.ars "arsenal runtime error: out of stack: too many calls inside each other"
expect_run_err tests/err_endless_recursion_in_task.ars "before"
if [ -e /dev/full ]; then
    expect_run_err tests/err_lost_file_write.ars "could not write everything to a file"
    expect_run_err tests/err_lost_file_write_at_end.ars "could not write everything to a file"
fi
expect_run_err tests/err_list_oob.ars "index out of bounds"
expect_run_err tests/err_file_read_missing.ars "read_file: failed to open file"
expect_run_err tests/err_zero_byte_file.ars "input has a zero byte, which text cannot hold"
expect_run_err tests/err_too_big_add.ars "arsenal runtime error: number too big: the result does not fit in an int"
expect_run_err tests/err_too_big_subtract.ars "arsenal runtime error: number too big: the result does not fit in an int"
expect_run_err tests/err_too_big_multiply.ars "arsenal runtime error: number too big: the result does not fit in an int"
expect_run_err tests/err_too_big_minus.ars "arsenal runtime error: number too big: the result does not fit in an int"
expect_run_err tests/err_too_big_minus_literal.ars "number too big"
expect_run_err tests/err_send_closed_pipe.ars "cannot send: the pipe is closed"
expect_run_err tests/err_send_pipe_closed_while_waiting.ars "cannot send: the pipe is closed"
expect_run_err tests/err_stuck_take.ars "stuck: every task is waiting on a pipe, and none can go on"
expect_run_err tests/err_stuck_send.ars "stuck: every task is waiting on a pipe, and none can go on"
expect_run_err tests/err_stuck_tasks.ars "stuck: every task is waiting on a pipe, and none can go on"
expect_run_err tests/err_stuck_after_last_task.ars "stuck: every task is waiting on a pipe, and none can go on"
expect_run_err tests/err_div_zero.ars "division by zero"
expect_run_err tests/err_mix_ref_outlives_block.ars "use after free: stale reference"
expect_run_err tests/err_mix_ref_outlives_function.ars "use after free: stale reference"
expect_run_err tests/err_mix_min_div.ars "number too big: the result does not fit in an int"
expect_run_err tests/err_mix_min_mod.ars "number too big: the result does not fit in an int"
expect_run_err tests/err_mix_index_negative.ars "index out of bounds"
expect_run_err tests/err_mix_index_huge.ars "index out of bounds"

# Code that is far too long gets an error, not a crash
expect_too_long() {
    local name="$1"
    local start="$2"
    local part="$3"
    local end="$4"
    local message="$5"
    local file="tests/.tmp/too_long.ars"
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
out=$(CC=tests/.tmp/killed_cc "$BIN" run tests/ok_borrow.ars 2>&1) || true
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
    if out=$("$BIN" run tests/ok_borrow.ars 2>&1 >/dev/full); then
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
echo '#error the runtime of the current folder was used' > "$planted/runtime/arsenal_rt.c"
ln -sf "$PWD/arsenal" "$planted/bin/arsenal"
for folder in "$PWD" "$PWD/$planted/bin"; do
    if out=$(cd "$planted" && PATH="$folder:$PATH" arsenal run ../../ok_borrow.ars 2>&1); then
        echo "PASS runtime folder"
        PASS=$((PASS + 1))
    else
        echo "FAIL runtime folder with $folder in PATH: $out"
        FAIL=$((FAIL + 1))
    fi
done
rm -rf "$planted"

# Runtime generational pool unit tests
if cc -std=c11 -Wall -Wextra -Werror -Wpedantic -O2 -g tests/test_gen_pool.c runtime/arsenal_rt.c -pthread -o tests/.tmp/test_gen_pool; then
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

if out=$(cc -std=c11 -Wall -Wextra -Werror -Wpedantic -O2 -g tests/test_interrupted.c runtime/arsenal_rt.c -pthread \
        -o tests/.tmp/test_interrupted 2>&1 && tests/.tmp/test_interrupted 2>&1); then
    echo "PASS rt interrupted network calls"
    PASS=$((PASS + 1))
else
    echo "FAIL rt interrupted network calls: $out"
    FAIL=$((FAIL + 1))
fi
rm -f tests/.tmp/test_interrupted

if out=$(cc -std=c11 -Wall -Wextra -Werror -Wpedantic -O2 -g tests/test_zero_byte.c runtime/arsenal_rt.c -pthread \
        -o tests/.tmp/test_zero_byte 2>&1 && tests/.tmp/test_zero_byte 2>&1); then
    echo "PASS rt interrupted network calls"
    PASS=$((PASS + 1))
else
    echo "FAIL rt interrupted network calls: $out"
    FAIL=$((FAIL + 1))
fi
rm -f tests/.tmp/test_zero_byte

# A file named arsenal_rt.h in the temporary folder must never reach a build.
# The test plants one in a private /tmp, so other builds on the machine never see it.
if unshare -rm true 2>/dev/null; then
    if out=$(unshare -rm sh -c 'mount -t tmpfs tmpfs /tmp &&
            printf "#error planted header was used\n" > /tmp/arsenal_rt.h &&
            "$1" run "$2"' sh "$PWD/$BIN" "$PWD/tests/ok_own_print.ars" 2>&1 </dev/null) &&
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

# clang nests brackets 256 deep by default and crashes on long chains with the normal stack.
if command -v clang > /dev/null; then
    if out=$(CC=clang "$BIN" run tests/ok_long_chains.ars 2>&1) && [ "$out" = $'300\n300\n299' ]; then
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
if out=$("$BIN" check tests/ok_own_print.ars extra 2>&1); then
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
cp tests/ok_own_print.ars tests/.tmp/own_output/app.ars
cp tests/ok_own_print.ars tests/.tmp/own_output/folder/app.ars
ln tests/.tmp/own_output/app.ars tests/.tmp/own_output/linked.ars
expect_source_kept "refuses -o naming the source" tests/.tmp/own_output/app.ars \
    tests/.tmp/own_output/app.ars -o tests/.tmp/own_output/app.ars
expect_source_kept "refuses -o naming the source by another path" tests/.tmp/own_output/app.ars \
    tests/.tmp/own_output/app.ars -o tests/.tmp/own_output/../own_output/app.ars
expect_source_kept "refuses -o naming a hard link to the source" tests/.tmp/own_output/app.ars \
    tests/.tmp/own_output/app.ars -o tests/.tmp/own_output/linked.ars
expect_source_kept "refuses -o naming a file of the folder" tests/.tmp/own_output/folder/app.ars \
    tests/.tmp/own_output/folder -o tests/.tmp/own_output/folder/app.ars
rm -rf tests/.tmp/own_output

echo "---"
echo "Passed: $PASS  Failed: $FAIL"
[ "$FAIL" -eq 0 ]
