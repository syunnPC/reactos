/* SPDX-License-Identifier: MIT */

#include <windows.h>
#include <unknwn.h>
#include <new>
#include <stdio.h>
#include <stdlib.h>

static unsigned int LiveObjects;

struct LifetimeCheck
{
    ~LifetimeCheck()
    {
        if (LiveObjects != 0)
            abort();
        puts("cpprt: destructors passed");
    }
};

class Object final : public IUnknown
{
    ULONG References = 1;

public:
    Object() { ++LiveObjects; }
    ~Object() { --LiveObjects; }

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID iid, void** result) override
    {
        if (!result)
            return E_POINTER;
        *result = nullptr;
        if (!IsEqualIID(iid, IID_IUnknown))
            return E_NOINTERFACE;
        *result = static_cast<IUnknown*>(this);
        AddRef();
        return S_OK;
    }

    ULONG STDMETHODCALLTYPE AddRef() override { return ++References; }

    ULONG STDMETHODCALLTYPE Release() override
    {
        if (--References)
            return References;
        delete this;
        return 0;
    }
};

struct Base
{
    virtual ~Base() = default;
};

struct Left : virtual Base {};
struct Right : virtual Base {};
struct Both : Left, Right {};

static __declspec(noinline) bool CheckCast(Left* left, Right* right)
{
    return dynamic_cast<Right*>(left) == right;
}

static LifetimeCheck Check;
static Object Global;

static Object& Local()
{
    static Object object;
    return object;
}

static __declspec(noinline) bool Dispatch(IUnknown* object)
{
    void* result;
    if (object->QueryInterface(IID_IUnknown, &result) != S_OK || result != object)
        return false;
    return dynamic_cast<Object*>(object) == object &&
           static_cast<IUnknown*>(result)->Release() == 1 && object->Release() == 0;
}

int main()
{
    if (LiveObjects != 1 || &Local() != &Local() || LiveObjects != 2)
        return 1;
    if (!Dispatch(new Object) || LiveObjects != 2)
        return 2;
    Object* array = new(std::nothrow) Object[3];
    if (!array || LiveObjects != 5)
        return 3;
    delete[] array;
    if (LiveObjects != 2)
        return 4;
    Left left;
    Both both;
    if (!CheckCast(&left, nullptr) || !CheckCast(&both, &both))
        return 5;
    puts("cpprt: constructors, allocation, RTTI and IUnknown passed");
    return 0;
}
