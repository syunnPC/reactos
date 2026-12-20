/*
 * PROJECT:     ReactOS SDK
 * LICENSE:     BSD Zero Clause License (https://spdx.org/licenses/0BSD)
 * PURPOSE:     AMD64 PSEH scope tracking and unwind table generation
 * COPYRIGHT:   Copyright 2021 Jérôme Gardou
 *              Copyright 2024 Timo Kreuzer <timo.kreuzer@reactos.org>
 */

#include <gcc-plugin.h>
#include <plugin-version.h>
#include <function.h>
#include <tree.h>
#include <c-family/c-pragma.h>
#include <diagnostic-core.h>
#include <context.h>
#include <tree-pass.h>
#include <rtl.h>
#include <stringpool.h>
#include <attribs.h>

#include <algorithm>
#include <sstream>
#include <unordered_map>
#include <vector>

#if defined(_WIN32) || defined(WIN32)
#define VISIBLE __declspec(dllexport)
#else
#define VISIBLE __attribute__((__visibility__("default")))
#endif

int VISIBLE plugin_is_GPL_compatible = 1;

struct seh_scope
{
    bool is_except;
    int filter;
    int target;
    seh_scope *parent;
    unsigned int depth;
};

static void
prepare_seh_function(tree decl)
{
    /* Each function has one frame and one language-specific handler. */
    DECL_UNINLINABLE(decl) = 1;
    DECL_DECLARED_INLINE_P(decl) = 0;
    DECL_ATTRIBUTES(decl) = tree_cons(get_identifier("noclone"), NULL_TREE, DECL_ATTRIBUTES(decl));
    cfun->machine->accesses_prev_frame = 1;

    gcc_options opts = global_options;
    gcc_options set = global_options_set;
    cl_optimization_restore(&opts, &set, opts_for_fn(decl));

    /* Do not generate a second personality for the cleanup markers. */
    opts.x_flag_exceptions = 0;
    /* A shared tail cannot have two different exception continuations. */
    opts.x_flag_tree_tail_merge = 0;
    opts.x_flag_crossjumping = 0;
    /* Keep protected calls and their return PCs in this runtime function. */
    opts.x_flag_reorder_blocks_and_partition = 0;
    opts.x_flag_optimize_sibling_calls = 0;
    DECL_FUNCTION_SPECIFIC_OPTIMIZATION(decl) = build_optimization_node(&opts, &set);
}

static void
handle_seh_pragma(cpp_reader *)
{
    tree x, arg, id;
    if (!cfun || pragma_lex(&x) != CPP_OPEN_PAREN || pragma_lex(&arg) != CPP_NAME)
    {
        error("invalid %<#pragma REACTOS seh%>");
        return;
    }

    /* Keep the scope descriptors on the declaration so that C++ template
     * instantiations inherit them together with their optimization flags. */
    tree &attrs = DECL_ATTRIBUTES(current_function_decl);
    tree seh = lookup_attribute("reactos_seh", attrs);
    const char *op = IDENTIFIER_POINTER(arg);
    if (!strcmp(op, "push") && pragma_lex(&x) == CPP_COMMA &&
        pragma_lex(&id) == CPP_NUMBER && tree_fits_uhwi_p(id))
    {
        if (!seh)
        {
            prepare_seh_function(current_function_decl);
            seh = attrs = tree_cons(get_identifier("reactos_seh"), NULL_TREE, attrs);
        }
        TREE_VALUE(seh) = tree_cons(id, NULL_TREE, TREE_VALUE(seh));
    }
    else if (seh && (!strcmp(op, "except") || !strcmp(op, "finally")))
    {
        tree scope = TREE_VALUE(seh);
        while (scope && TREE_VALUE(scope))
            scope = TREE_CHAIN(scope);
        if (!scope)
        {
            error("unmatched PSEH handler");
            return;
        }
        TREE_VALUE(scope) = !strcmp(op, "except") ? integer_one_node : integer_zero_node;
    }
    else
    {
        error("unmatched %<#pragma REACTOS seh%>");
        return;
    }

    if (pragma_lex(&x) != CPP_CLOSE_PAREN || pragma_lex(&x) != CPP_EOF)
        error("invalid %<#pragma REACTOS seh%>");
}

static void
register_seh_pragmas(void *, void *)
{
    c_register_pragma("REACTOS", "seh", handle_seh_pragma);
}

struct seh_range
{
    seh_scope *scope;
    rtx_insn *first;
    rtx_insn *last;
};

static void
emit_asm(rtx_insn *insn, const std::string &text, bool before)
{
    rtx pattern = gen_rtx_ASM_INPUT_loc(VOIDmode, ggc_strdup(text.c_str()), DECL_SOURCE_LOCATION(cfun->decl));
    MEM_VOLATILE_P(pattern) = 1;
    if (before)
        emit_insn_before(pattern, insn);
    else
        emit_insn_after(pattern, insn);
}

static void
emit_table(std::vector<seh_range> &ranges)
{
    if (ranges.empty())
        return;

    /* The dispatcher searches from the innermost protected region out. */
    std::sort(ranges.begin(), ranges.end(), [](const seh_range &a, const seh_range &b)
    {
        return a.scope->depth > b.scope->depth;
    });

    std::ostringstream table;
    bool unwind = false, except = false;
    for (auto &range : ranges)
    {
        except |= range.scope->is_except;
        unwind |= !range.scope->is_except;
    }

    table << ".seh_handler __C_specific_handler";
    if (unwind)
        table << ", @unwind";
    if (except)
        table << ", @except";
    table << "\n\t.seh_handlerdata\n\t.long " << ranges.size();

    static unsigned int serial;
    std::unordered_map<rtx_insn *, std::string> ends;
    for (auto &range : ranges)
    {
        std::string label = ".Lseh" + std::to_string(serial++);
        emit_asm(range.first, label + "b:", true);

        /* A call's return PC must also be inside the half-open interval. */
        auto end = ends.emplace(range.last, label + "e");
        if (end.second)
            emit_asm(range.last, (CALL_P(range.last) ? "nop\n\t" : "") + label + "e:", false);

        table << "\n\t.rva " << label << "b, " << end.first->second << ", .L" << range.scope->filter;
        if (range.scope->is_except)
            table << ", .L" << range.scope->target;
        else
            table << "\n\t.long 0";
    }
    table << "\n\t.seh_code";
    emit_asm(ranges.front().first, table.str(), true);
}

static const pass_data seh_pass_data =
{
    RTL_PASS, "pseh", OPTGROUP_NONE, TV_NONE, PROP_rtl | PROP_cfg, 0, 0, 0, 0
};

class seh_pass : public rtl_opt_pass
{
public:
    seh_pass(gcc::context *ctxt) : rtl_opt_pass(seh_pass_data, ctxt) {}

    bool gate(function *fn) override
    {
        return lookup_attribute("reactos_seh", DECL_ATTRIBUTES(fn->decl));
    }

    unsigned int execute(function *fn) override
    {
        if (DECL_FUNCTION_PERSONALITY(fn->decl))
        {
            error("cannot mix PSEH with C++ exception handling");
            return 0;
        }

        std::unordered_map<unsigned int, seh_scope> scopes;
        tree seh = lookup_attribute("reactos_seh", DECL_ATTRIBUTES(fn->decl));
        for (tree item = TREE_VALUE(seh); item; item = TREE_CHAIN(item))
        {
            if (!TREE_VALUE(item))
            {
                error("unterminated PSEH scope");
                return 0;
            }
            scopes[TREE_INT_CST_LOW(TREE_PURPOSE(item))].is_except = integer_onep(TREE_VALUE(item));
        }

        /* Only the fallthrough of an enter marker enters the protected
         * region. Its filter and handler execute in the enclosing scope. */
        basic_block start = single_succ(ENTRY_BLOCK_PTR_FOR_FN(fn));
        std::vector<basic_block> work = {start};
        std::unordered_map<basic_block, seh_scope *> incoming = {{start, nullptr}};
        std::unordered_map<rtx_insn *, seh_scope *> membership;
        while (!work.empty())
        {
            basic_block bb = work.back();
            work.pop_back();
            seh_scope *scope = incoming.at(bb);
            seh_scope *enter = nullptr;
            rtx_insn *insn;
            FOR_BB_INSNS(bb, insn)
            {
                if (!NONDEBUG_INSN_P(insn) || GET_CODE(PATTERN(insn)) == USE ||
                    GET_CODE(PATTERN(insn)) == CLOBBER)
                    continue;

                rtx op = extract_asm_operands(PATTERN(insn));
                if (op)
                {
                    const char *text = ASM_OPERANDS_TEMPLATE(op);
                    if (!strcmp(text, "# seh leave"))
                    {
                        if (!scope)
                        {
                            error("unmatched PSEH exit");
                            return 0;
                        }
                        scope = scope->parent;
                        continue;
                    }
                    static const char prefix[] = "# seh enter ";
                    if (ASM_OPERANDS_LABEL_LENGTH(op) == 2 && startswith(text, prefix))
                    {
                        auto it = scopes.find(atoi(text + sizeof(prefix) - 1));
                        if (it == scopes.end())
                        {
                            error("unknown PSEH scope");
                            return 0;
                        }
                        enter = &it->second;
                        enter->parent = scope;
                        enter->depth = scope ? scope->depth + 1 : 1;
                        enter->filter = CODE_LABEL_NUMBER(XEXP(ASM_OPERANDS_LABEL(op, 0), 0));
                        enter->target = CODE_LABEL_NUMBER(XEXP(ASM_OPERANDS_LABEL(op, 1), 0));
                        continue;
                    }
                    if (!*text)
                        continue;
                }
                membership[insn] = scope;
            }

            edge e;
            edge_iterator ei;
            FOR_EACH_EDGE(e, ei, bb->succs)
            {
                if (e->dest == EXIT_BLOCK_PTR_FOR_FN(fn))
                    continue;
                auto next = enter && (e->flags & EDGE_FALLTHRU) ? enter : scope;
                auto result = incoming.emplace(e->dest, next);
                if (result.second)
                    work.push_back(e->dest);
                else if (result.first->second != next)
                {
                    error("inconsistent PSEH scopes at control flow join");
                    return 0;
                }
            }
        }

        /* Keep enclosing intervals open across nested scopes. */
        std::vector<seh_range> ranges;
        std::vector<size_t> active;
        basic_block bb;
        FOR_EACH_BB_FN(bb, fn)
        {
            rtx_insn *insn;
            FOR_BB_INSNS(bb, insn)
            {
                auto it = membership.find(insn);
                if (it == membership.end())
                    continue;
                auto scope = it->second;
                active.resize(scope ? scope->depth : 0, SIZE_MAX);
                while (scope)
                {
                    auto &index = active[scope->depth - 1];
                    if (index == SIZE_MAX || ranges[index].scope != scope)
                    {
                        index = ranges.size();
                        ranges.push_back({scope, insn, insn});
                    }
                    ranges[index].last = insn;
                    scope = scope->parent;
                }
            }
        }
        emit_table(ranges);
        return 0;
    }
};

extern "C" VISIBLE int
plugin_init(struct plugin_name_args *info, struct plugin_gcc_version *version)
{
    if (!plugin_default_version_check(version, &gcc_version))
    {
        error("expected GCC %d.%d", GCCPLUGIN_VERSION_MAJOR, GCCPLUGIN_VERSION_MINOR);
        return 1;
    }

    register_callback(info->base_name, PLUGIN_PRAGMAS, register_seh_pragmas, nullptr);
    register_pass_info pass = {new seh_pass(g), "alignments", 1, PASS_POS_INSERT_BEFORE};
    register_callback(info->base_name, PLUGIN_PASS_MANAGER_SETUP, nullptr, &pass);
    return 0;
}
