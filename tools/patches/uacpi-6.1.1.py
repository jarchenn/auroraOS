"""1.4: Aurora's local fixes to the pinned uACPI 6.1.1 (applied by
tools/fetch_deps.py after the archive's SHA-256 was verified; each `old`
must occur exactly once, otherwise the fetch fails). Found by
tools/fuzz_power.py (finding F-1.4-2, D-1.4-9); not in uACPI 7.0.0's
release notes either, so it is carried here until upstream has it.

F-1.4-2: a PkgLength may describe more bytes than the method (or the
enclosing block) holds. begin_block_execution then makes a code block that
ends past the code, and peek_next_op computes `block->end - code_offset`
with an offset beyond the end: the read runs off the method's code buffer
(heap-buffer-overflow under ASan, reached through a GPE method). A
PkgLength reaching past the code, or an inner block ending after its
enclosing block, is malformed AML and is rejected as AML_BAD_ENCODING.
"""

PATCHES = [
    ("source/interpreter.c",
     """    out_pkg->end = out_pkg->begin + size;
    if (uacpi_unlikely(out_pkg->end < out_pkg->begin)) {
        uacpi_error(
            "PkgLength overflow: start=%u, size=%u", out_pkg->begin, size
        );
        return UACPI_STATUS_AML_BAD_ENCODING;
    }
""",
     """    out_pkg->end = out_pkg->begin + size;
    if (uacpi_unlikely(out_pkg->end < out_pkg->begin)) {
        uacpi_error(
            "PkgLength overflow: start=%u, size=%u", out_pkg->begin, size
        );
        return UACPI_STATUS_AML_BAD_ENCODING;
    }

    /* Aurora F-1.4-2: never past the end of the code being executed */
    if (uacpi_unlikely(out_pkg->end > frame->method->size)) {
        uacpi_error(
            "PkgLength past the end of the code: start=%u, size=%u, code=%u",
            out_pkg->begin, size, frame->method->size
        );
        return UACPI_STATUS_AML_BAD_ENCODING;
    }
"""),
    ("source/interpreter.c",
     """    struct package_length *pkg;
    struct code_block *block;

    block = code_block_array_alloc(&cur_frame->code_blocks);
    if (uacpi_unlikely(block == UACPI_NULL))
        return UACPI_STATUS_OUT_OF_MEMORY;

    pkg = &item_array_at(&op_ctx->items, 0)->pkg;
""",
     """    struct package_length *pkg;
    struct code_block *block, *parent;

    /* Aurora F-1.4-2: a block must end inside the block that contains it */
    pkg = &item_array_at(&op_ctx->items, 0)->pkg;
    parent = code_block_array_last(&cur_frame->code_blocks);
    if (uacpi_unlikely(pkg->end > cur_frame->method->size ||
                       (parent != UACPI_NULL && pkg->end > parent->end))) {
        uacpi_error("block [%u..%u] ends outside its enclosing code",
                    pkg->begin, pkg->end);
        return UACPI_STATUS_AML_BAD_ENCODING;
    }

    block = code_block_array_alloc(&cur_frame->code_blocks);
    if (uacpi_unlikely(block == UACPI_NULL))
        return UACPI_STATUS_OUT_OF_MEMORY;

    pkg = &item_array_at(&op_ctx->items, 0)->pkg;
"""),
]
