/*
 * Copyright (c) Atmosphère-NX
 *
 * This program is free software; you can redistribute it and/or modify it
 * under the terms and conditions of the GNU General Public License,
 * version 2, as published by the Free Software Foundation.
 *
 * This program is distributed in the hope it will be useful, but WITHOUT
 * ANY WARRANTY; without even the implied warranty of MERCHANTABILITY or
 * FITNESS FOR A PARTICULAR PURPOSE.  See the GNU General Public License for
 * more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with this program.  If not, see <http://www.gnu.org/licenses/>.
 */
#include <haze.hpp>
#include <vector>
#include <strings.h>

namespace haze {

    void PtpObjectDatabase::Initialize(PtpObjectHeap *object_heap) {
        m_object_heap = object_heap;
        m_object_heap->Initialize();

        std::construct_at(std::addressof(m_name_tree));
        std::construct_at(std::addressof(m_object_id_tree));

        m_next_object_id = 1;
    }

    void PtpObjectDatabase::Finalize() {
        std::destroy_at(std::addressof(m_object_id_tree));
        std::destroy_at(std::addressof(m_name_tree));

        m_next_object_id = 0;

        m_object_heap->Finalize();
        m_object_heap = nullptr;
    }

    Result PtpObjectDatabase::CreateOrFindObject(const char *parent_name, const char *name, u32 parent_id, u32 storage_id, PtpObject **out_object) {
        constexpr auto separator = "/";

        /* Calculate length of the new name with null terminator. */
        const size_t parent_name_len = util::Strlen(parent_name);
        const size_t separator_len   = util::Strlen(separator);
        const size_t name_len        = util::Strlen(name);
        const size_t terminator_len  = 1;
        const size_t alloc_len       = sizeof(PtpObject) + parent_name_len + separator_len + name_len + terminator_len;

        /* Allocate memory for the object. */
        PtpObject * const object = m_object_heap->Allocate<PtpObject>(alloc_len);
        R_UNLESS(object != nullptr, haze::ResultOutOfMemory());

        /* Build the object name. */
        std::strncpy(object->m_name,                                   parent_name, parent_name_len + terminator_len);
        std::strncpy(object->m_name + parent_name_len,                 separator,   separator_len + terminator_len);
        std::strncpy(object->m_name + parent_name_len + separator_len, name,        name_len + terminator_len);

        {
            /* Ensure we maintain a clean state on failure. */
            auto guard = SCOPE_GUARD { m_object_heap->Deallocate(object, alloc_len); };

            /* Check if an object with this name already exists. If it does, we can just return it here. */
            if (auto * const existing = this->GetObjectByName(object->GetName()); existing != nullptr) {
                *out_object = existing;
                R_SUCCEED();
            }

            /* Persist the reference to the object. */
            guard.Cancel();
        }


        /* Set object properties. */
        object->m_parent_id = parent_id;
        object->m_storage_id = storage_id;
        object->m_object_id = 0;

        /* Set output. */
        *out_object = object;

        /* We succeeded. */
        R_SUCCEED();
    }

    void PtpObjectDatabase::RegisterObject(PtpObject *object, u32 desired_id) {
        /* If the object is already registered, skip registration. */
        if (object->GetIsRegistered()) {
            return;
        }

        /* Set desired object ID. */
        if (desired_id == 0) {
            desired_id = m_next_object_id++;
        }

        /* Insert object into trees. */
        object->Register(desired_id);
        m_object_id_tree.insert(*object);
        m_name_tree.insert(*object);
    }

    void PtpObjectDatabase::UnregisterObject(PtpObject *object) {
        /* If the object is not registered, skip trying to unregister. */
        if (!object->GetIsRegistered()) {
            return;
        }

        /* Remove object from trees. */
        m_object_id_tree.erase(m_object_id_tree.iterator_to(*object));
        m_name_tree.erase(m_name_tree.iterator_to(*object));
        object->Unregister();
    }

    void PtpObjectDatabase::DeleteObject(PtpObject *object) {
        /* Unregister the object as required. */
        this->UnregisterObject(object);

        /* Free the object. */
        m_object_heap->Deallocate(object, sizeof(PtpObject) + std::strlen(object->GetName()) + 1);
    }

    Result PtpObjectDatabase::CreateAndRegisterObjectId(const char *parent_name, const char *name, u32 parent_id, u32 storage_id, u32 *out_object_id) {
        /* Try to create the object. */
        PtpObject *object;
        R_TRY(this->CreateOrFindObject(parent_name, name, parent_id, storage_id, std::addressof(object)));

        /* We succeeded, so register it. */
        this->RegisterObject(object);

        /* Set the output ID. */
        *out_object_id = object->GetObjectId();

        R_SUCCEED();
    }

    Result PtpObjectDatabase::RetargetObject(PtpObject *object, const char *new_full_name, u32 new_parent_id, PtpObject **out_object) {
        const size_t old_len = std::strlen(object->GetName());
        const size_t new_len = std::strlen(new_full_name);
        const u32 object_id  = object->GetObjectId();
        const bool registered = object->GetIsRegistered();

        if (new_len <= old_len) {
            /* The new path fits into the existing allocation: rewrite in place. */
            if (registered) {
                this->UnregisterObject(object);
            }
            std::memcpy(object->m_name, new_full_name, new_len + 1);
            object->m_parent_id = new_parent_id;
            if (registered) {
                this->RegisterObject(object, object_id);
            }
            if (out_object != nullptr) {
                *out_object = object;
            }
            R_SUCCEED();
        }

        /* The new path is longer: allocate a fresh object and carry the id over. */
        const size_t alloc_len = sizeof(PtpObject) + new_len + 1;
        PtpObject * const fresh = m_object_heap->Allocate<PtpObject>(alloc_len);
        R_UNLESS(fresh != nullptr, haze::ResultOutOfMemory());

        std::memcpy(fresh->m_name, new_full_name, new_len + 1);
        fresh->m_parent_id  = new_parent_id;
        fresh->m_storage_id = object->m_storage_id;
        fresh->m_object_id  = 0;

        if (registered) {
            this->UnregisterObject(object);
        }
        this->DeleteObject(object);

        if (registered) {
            this->RegisterObject(fresh, object_id);
        }
        if (out_object != nullptr) {
            *out_object = fresh;
        }
        R_SUCCEED();
    }

    Result PtpObjectDatabase::RetargetDescendants(const char *old_prefix, const char *new_prefix) {
        const size_t old_len = std::strlen(old_prefix);
        const size_t new_len = std::strlen(new_prefix);

        /* Collect first: retargeting mutates the trees we would otherwise iterate. */
        std::vector<u32> ids;
        for (auto it = m_object_id_tree.begin(); it != m_object_id_tree.end(); ++it) {
            const char *name = it->GetName();
            if (std::strlen(name) > old_len && name[old_len] == '/' && strncasecmp(name, old_prefix, old_len) == 0) {
                ids.push_back(it->GetObjectId());
            }
        }

        for (const u32 id : ids) {
            PtpObject *obj = this->GetObjectById(id);
            if (obj == nullptr) {
                continue;
            }
            const char *suffix = obj->GetName() + old_len; /* starts with '/' */
            const size_t suffix_len = std::strlen(suffix);
            std::vector<char> buf(new_len + suffix_len + 1);
            std::memcpy(buf.data(), new_prefix, new_len);
            std::memcpy(buf.data() + new_len, suffix, suffix_len + 1);

            /* If a stale cached object already occupies the new path, drop it. */
            if (PtpObject *clash = this->GetObjectByName(buf.data()); clash != nullptr && clash != obj) {
                this->DeleteObject(clash);
            }

            R_TRY(this->RetargetObject(obj, buf.data(), obj->GetParentId(), nullptr));
        }

        R_SUCCEED();
    }

    PtpObject *PtpObjectDatabase::GetObjectById(u32 object_id) {
        /* Find in ID mapping. */
        if (auto it = m_object_id_tree.find_key(object_id); it != m_object_id_tree.end()) {
            return std::addressof(*it);
        } else {
            return nullptr;
        }
    }

    PtpObject *PtpObjectDatabase::GetObjectByName(const char *name) {
        /* Find in name mapping. */
        if (auto it = m_name_tree.find_key(name); it != m_name_tree.end()) {
            return std::addressof(*it);
        } else {
            return nullptr;
        }
    }
}
