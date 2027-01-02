/* lumilang.storage: what an app finds again after a restart, a dict's values by name, each one JSON text in cap_keep. @req PLG-206 */
#include <string.h>

#include "py/obj.h"
#include "py/runtime.h"

#include "cap_keep_app.h"
#include "python_dev.h"
#include "python_json.h"
#include "python_lumilang_core.h"

static MP_NORETURN void refused(esp_err_t result)
{
    if (result == ESP_ERR_INVALID_ARG) mp_raise_ValueError(MP_ERROR_TEXT("storage: a name is 1 to 15 bytes"));
    mp_raise_msg(&mp_type_OSError, result == ESP_ERR_INVALID_SIZE ? MP_ERROR_TEXT("storage: full, 4000 bytes and 32 names an app")
                 : result == ESP_ERR_NO_MEM ? MP_ERROR_TEXT("storage: the panel is full")
                 : result == ESP_ERR_NOT_FINISHED ? MP_ERROR_TEXT("storage: written too often")
                 : result == ESP_ERR_NOT_SUPPORTED ? MP_ERROR_TEXT("storage: for installed apps")
                 : MP_ERROR_TEXT("storage: flash error"));
}

static esp_err_t ask(mp_obj_t name_in, void *bytes, size_t *length, bool write)
{
    size_t named;
    const char *name = mp_obj_str_get_data(name_in, &named);
    if (strlen(name) != named) refused(ESP_ERR_INVALID_ARG);   /* a NUL inside: another name to C */
    python_store_t asked = { name, bytes, *length, write, ESP_OK };
    python_dev_waited(python_dev_store(&asked), "lumilang.storage");
    *length = asked.length;
    return asked.result;
}

/* The stored value, or MP_OBJ_NULL: there is none, or what is there is no JSON. */
static mp_obj_t load(mp_obj_t name)
{
    size_t length = 0;
    esp_err_t result = ask(name, NULL, &length, false);
    if (result == ESP_ERR_NOT_FOUND) return MP_OBJ_NULL;
    if (result != ESP_ERR_INVALID_SIZE) refused(result);
    char *text = m_new(char, length + 1);
    if (ask(name, text, &length, false) != ESP_OK) return MP_OBJ_NULL;
    nlr_buf_t nlr;
    if (nlr_push(&nlr) == 0) {
        mp_obj_t value = MP_OBJ_FROM_PTR(python_json_read(text, length));
        nlr_pop();
        m_del(char, text, length + 1);
        return value;
    }
    if (!mp_obj_exception_match(MP_OBJ_FROM_PTR(nlr.ret_val), MP_OBJ_FROM_PTR(&mp_type_ValueError))) nlr_jump(nlr.ret_val);
    return MP_OBJ_NULL;
}

static mp_obj_t storage_item(mp_obj_t self, mp_obj_t name, mp_obj_t value)
{
    (void) self;
    if (value == MP_OBJ_SENTINEL) {
        value = load(name);
        if (value == MP_OBJ_NULL) mp_raise_type_arg(&mp_type_KeyError, name);
        return value;
    }
    vstr_t text = { 0 };   /* as long as the value's text, not the quota: a heap in pieces has no 4,001 bytes in a row */
    if (value != MP_OBJ_NULL) {
        vstr_init(&text, 32);
        python_json_kept(MP_OBJ_TO_PTR(value), &text, CAP_KEEP_APP_QUOTA + 1);
    }
    size_t length = text.len;
    esp_err_t result = ask(name, value != MP_OBJ_NULL ? text.buf : NULL, &length, true);
    vstr_clear(&text);
    if (result != ESP_OK) refused(result);
    return mp_const_none;
}

static mp_obj_t storage_get(size_t count, const mp_obj_t *arguments)
{
    mp_obj_t value = load(arguments[1]);
    return value != MP_OBJ_NULL ? value : count > 2 ? arguments[2] : mp_const_none;
}
static MP_DEFINE_CONST_FUN_OBJ_VAR_BETWEEN(storage_get_obj, 2, 3, storage_get);

static const mp_rom_map_elem_t storage_methods_table[] = { { MP_ROM_QSTR(MP_QSTR_get), MP_ROM_PTR(&storage_get_obj) } };
static MP_DEFINE_CONST_DICT(storage_methods, storage_methods_table);
static MP_DEFINE_CONST_OBJ_TYPE(storage_type, MP_QSTR_storage, MP_TYPE_FLAG_NONE, subscr, storage_item, locals_dict, &storage_methods);
const mp_obj_base_t python_storage_obj = { &storage_type };
