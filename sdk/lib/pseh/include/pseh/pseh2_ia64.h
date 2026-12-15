/*
 * PROJECT:     ReactOS Portable Structured Exception Handling
 * LICENSE:     MIT (https://spdx.org/licenses/MIT)
 * PURPOSE:     IA-64 GCC exception scopes
 */

#pragma once

struct _EXCEPTION_POINTERS;

typedef struct _SEH2_SCOPE
{
    struct _SEH2_SCOPE *Previous;
    void *Resume;
    long (*Filter)(struct _EXCEPTION_POINTERS *, void *);
    void (*Finally)(int, void *);
    void *Data;
    volatile unsigned long Code;
} _SEH2_SCOPE;

#ifdef __cplusplus
extern "C" {
#endif
int __attribute__((returns_twice))
_SEH2Enter(_SEH2_SCOPE *);
void
_SEH2Leave(_SEH2_SCOPE *);
#ifdef __cplusplus
}

/* Restore the stack on every exit, including break, continue and goto. */
struct _SEH2_STACK
{
    void *Pointer;

    __attribute__((always_inline)) ~_SEH2_STACK()
    {
        __builtin_stack_restore(Pointer);
    }
};

#define _SEH2_SAVE_STACK _SEH2_STACK _SEH2Stack = { __builtin_stack_save() }
#else
#define _SEH2_SAVE_STACK
#endif

#define _SEH2_TRY                                                              \
{                                                                              \
    __label__ _SEH2Body, _SEH2Setup, _SEH2Done;                                \
    _SEH2_SAVE_STACK;                                                          \
    _SEH2_SCOPE _SEH2Scope __attribute__((cleanup(_SEH2Leave)));               \
    __asm__ volatile (".personality _SEH2FrameHandler" ::: "memory");          \
    goto _SEH2Setup;                                                           \
_SEH2Body:                                                                     \
    {                                                                          \
        __label__ _SEH2LeaveTry;

#define _SEH2_SETUP                                                            \
    _SEH2LeaveTry: __attribute__((unused));                                    \
    }                                                                          \
    goto _SEH2Done;                                                            \
_SEH2Setup:;

#ifdef __cplusplus

/* The setup block is left before the try body runs. Keep the reference
 * captures alive in the enclosing frame until the scope is unlinked. */
#define _SEH2_CAPTURE                                                          \
    static_assert(__is_trivially_copyable(decltype(_SEH2Handler)),             \
                  "SEH captures must be trivially copyable");                  \
    _SEH2Scope.Data = __builtin_alloca(sizeof(_SEH2Handler));                  \
    __builtin_memcpy(_SEH2Scope.Data, &_SEH2Handler, sizeof(_SEH2Handler))

#define _SEH2_FINALLY                                                          \
    _SEH2_SETUP                                                                \
    {                                                                          \
        const bool _SEH2IsFinally = true;                                      \
        auto _SEH2Handler = [&](struct _EXCEPTION_POINTERS *,                  \
                               int _SEH2Abnormal __attribute__((unused)))      \
        {

#define _SEH2_EXCEPT(...)                                                      \
    _SEH2_SETUP                                                                \
    {                                                                          \
        const bool _SEH2IsFinally = false;                                     \
        auto _SEH2Handler = [&](struct _EXCEPTION_POINTERS *_SEH2Info          \
                               __attribute__((unused)), int) -> long           \
        {                                                                      \
            return (__VA_ARGS__);                                              \
        };                                                                     \
        _SEH2_CAPTURE;                                                         \
        _SEH2Scope.Filter = [](struct _EXCEPTION_POINTERS *Info, void *Data)   \
        {                                                                      \
            return (*static_cast<decltype(_SEH2Handler) *>(Data))(Info, 0);    \
        };                                                                     \
        _SEH2Scope.Finally = 0;                                                \
        if (!_SEH2Enter(&_SEH2Scope))                                          \
            goto _SEH2Body;                                                    \
        {

#define _SEH2_END                                                              \
        };                                                                     \
        if (_SEH2IsFinally)                                                    \
        {                                                                      \
            _SEH2_CAPTURE;                                                     \
            _SEH2Scope.Filter = 0;                                             \
            _SEH2Scope.Finally = [](int Abnormal, void *Data)                  \
            {                                                                  \
                (*static_cast<decltype(_SEH2Handler) *>(Data))(0, Abnormal);   \
            };                                                                 \
            _SEH2Enter(&_SEH2Scope);                                           \
            goto _SEH2Body;                                                    \
        }                                                                      \
    }                                                                          \
    _SEH2_DONE

#else

/* GCC represents nested functions by descriptors carrying the static chain. */
#define _SEH2_FINALLY                                                          \
    _SEH2_SETUP                                                                \
    auto void _SEH2Finally(int, void *);                                       \
    _SEH2Scope.Filter = 0;                                                     \
    _SEH2Scope.Finally = _SEH2Finally;                                         \
    _SEH2Scope.Data = 0;                                                       \
    _SEH2Enter(&_SEH2Scope);                                                   \
    goto _SEH2Body;                                                            \
    void _SEH2Finally(int _SEH2Abnormal __attribute__((unused)),               \
                      void *_SEH2Data __attribute__((unused)))                 \
    {

#define _SEH2_EXCEPT(...)                                                      \
    _SEH2_SETUP                                                                \
    long _SEH2Filter(struct _EXCEPTION_POINTERS *_SEH2Info                     \
                     __attribute__((unused)),                                  \
                     void *_SEH2Data __attribute__((unused)))                  \
    {                                                                          \
        return (__VA_ARGS__);                                                  \
    }                                                                          \
    _SEH2Scope.Filter = _SEH2Filter;                                           \
    _SEH2Scope.Finally = 0;                                                    \
    _SEH2Scope.Data = 0;                                                       \
    if (!_SEH2Enter(&_SEH2Scope))                                              \
        goto _SEH2Body;                                                        \
    {

#define _SEH2_END                                                              \
    }                                                                          \
    _SEH2_DONE

#endif

#define _SEH2_DONE                                                             \
_SEH2Done:;                                                                    \
}

#define _SEH2_GetExceptionInformation() (_SEH2Info)
#define _SEH2_GetExceptionCode() ((long)_SEH2Scope.Code)
#define _SEH2_AbnormalTermination() (_SEH2Abnormal)
#define _SEH2_LEAVE goto _SEH2LeaveTry
#define _SEH2_YIELD(Statement) Statement
#define _SEH2_VOLATILE volatile

#ifndef __try
#define __try _SEH2_TRY
#define __except _SEH2_EXCEPT
#define __finally _SEH2_FINALLY
#define __endtry _SEH2_END
#define __leave _SEH2_LEAVE
#endif
#define _exception_info() _SEH2_GetExceptionInformation()
#define _exception_code() _SEH2_GetExceptionCode()
#define _abnormal_termination() _SEH2_AbnormalTermination()
