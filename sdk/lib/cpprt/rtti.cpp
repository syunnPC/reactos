/* SPDX-License-Identifier: MIT */

#include <stddef.h>
#include <string.h>

// Class descriptors emitted by the Itanium C++ ABI.
namespace __cxxabiv1
{
    struct __class_type_info
    {
        virtual ~__class_type_info();
        const char* Name;
    };

    struct __si_class_type_info : __class_type_info
    {
        virtual ~__si_class_type_info();
        const __class_type_info* Base;
    };

    struct __base_class_type_info
    {
        const __class_type_info* Type;
        ptrdiff_t OffsetFlags;
        enum { Virtual = 1, Public = 2, OffsetShift = 8 };
    };

    struct __vmi_class_type_info : __class_type_info
    {
        virtual ~__vmi_class_type_info();
        unsigned int Flags;
        unsigned int Count;
        __base_class_type_info Bases[1];
    };

    __class_type_info::~__class_type_info() = default;
    __si_class_type_info::~__si_class_type_info() = default;
    __vmi_class_type_info::~__vmi_class_type_info() = default;
}

using namespace __cxxabiv1;

// Address points follow the offset-to-top and type descriptor words.
extern const void* const SingleVtable[] asm("_ZTVN10__cxxabiv120__si_class_type_infoE");
extern const void* const MultipleVtable[] asm("_ZTVN10__cxxabiv121__vmi_class_type_infoE");

namespace
{
    const void* const* Vtable(const void* object)
    {
        return *static_cast<const void* const* const*>(object);
    }

    bool SameType(const __class_type_info* left, const __class_type_info* right)
    {
        return left == right || !strcmp(left->Name, right->Name);
    }

    struct Match
    {
        const char* Address = nullptr;
        bool Ambiguous = false;

        void Add(const char* address)
        {
            // A shared virtual base can be reached along multiple paths.
            if (Address && Address != address)
                Ambiguous = true;
            Address = address;
        }
    };

    struct Cast
    {
        const void* Source;
        const __class_type_info* SourceType;
        const __class_type_info* TargetType;
        Match Downcast;
        Match Crosscast;
        bool TargetPublic;

        // Return whether Source is a public base of this particular subobject.
        bool Visit(const char* object, const __class_type_info* type, bool isPublic)
        {
            bool contains = object == Source && SameType(type, SourceType);
            if (Vtable(type) == SingleVtable + 2)
            {
                auto single = static_cast<const __si_class_type_info*>(type);
                contains |= Visit(object, single->Base, isPublic);
            }
            else if (Vtable(type) == MultipleVtable + 2)
            {
                auto multiple = static_cast<const __vmi_class_type_info*>(type);
                for (unsigned int i = 0; i < multiple->Count; ++i)
                {
                    const auto& base = multiple->Bases[i];
                    bool accessible = base.OffsetFlags & base.Public;
                    ptrdiff_t offset = base.OffsetFlags >> base.OffsetShift;
                    if (base.OffsetFlags & base.Virtual)
                    {
                        auto table = reinterpret_cast<const char*>(Vtable(object));
                        offset = *reinterpret_cast<const ptrdiff_t*>(table + offset);
                    }
                    if (Visit(object + offset, base.Type, isPublic && accessible) && accessible)
                        contains = true;
                }
            }
            if (SameType(type, TargetType))
            {
                if (contains)
                    Downcast.Add(object);
                Crosscast.Add(object);
                TargetPublic |= isPublic;
            }
            return contains;
        }
    };
}

extern "C" void* __dynamic_cast(const void* object, const __class_type_info* source,
                                const __class_type_info* target, ptrdiff_t)
{
    if (!object)
        return nullptr;

    auto table = Vtable(object);
    auto type = static_cast<const __class_type_info*>(table[-1]);
    auto top = static_cast<const char*>(object) + reinterpret_cast<const ptrdiff_t*>(table)[-2];
    Cast cast = {object, source, target, {}, {}, false};
    bool sourcePublic = cast.Visit(top, type, true);
    if (cast.Downcast.Address && !cast.Downcast.Ambiguous)
        return const_cast<char*>(cast.Downcast.Address);
    if (sourcePublic && cast.TargetPublic && !cast.Crosscast.Ambiguous)
        return const_cast<char*>(cast.Crosscast.Address);
    return nullptr;
}
