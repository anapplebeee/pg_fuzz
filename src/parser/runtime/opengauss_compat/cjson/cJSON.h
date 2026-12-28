#ifndef PGFUZZ_STUB_CJSON_H
#define PGFUZZ_STUB_CJSON_H
#include <stddef.h>
#ifdef __cplusplus
extern "C" {
#endif
typedef struct cJSON {
    struct cJSON *next;
    struct cJSON *prev;
    struct cJSON *child;
    int type;
    char *valuestring;
    int valueint;
    double valuedouble;
    char *string;
} cJSON;
enum { cJSON_False = 0, cJSON_True = 1, cJSON_NULL = 2, cJSON_Number = 3, cJSON_String = 4, cJSON_Array = 5, cJSON_Object = 6 };
cJSON *cJSON_CreateObject(void);
cJSON *cJSON_CreateArray(void);
cJSON *cJSON_CreateString(const char *s);
cJSON *cJSON_Parse(const char *s);
void cJSON_Delete(cJSON *item);
void cJSON_free(void *ptr);
char *cJSON_Print(const cJSON *item);
char *cJSON_GetStringValue(const cJSON *item);
cJSON *cJSON_GetObjectItem(const cJSON *object, const char *string);
int cJSON_AddNumberToObject(cJSON *object, const char *name, double number);
int cJSON_AddBoolToObject(cJSON *object, const char *name, int boolean);
int cJSON_AddStringToObject(cJSON *object, const char *name, const char *string);
int cJSON_AddItemToObject(cJSON *object, const char *name, cJSON *item);
int cJSON_AddItemToArray(cJSON *array, cJSON *item);
#ifdef __cplusplus
}
#endif
#endif