/*
 * ev_ipc3.h — 协议 1.5 命名管道 IPC3 的**线上协议常量**
 *
 * 权威来源 (两处互相印证, 都是 协议官方 官方 MIT 源码, 副本就在仓库里):
 *   · test/sdk3/  everything_sdk3 3.0.1.12 —— src/该协议3.c 的
 *     _EVERYTHING3_COMMAND_* / _EVERYTHING3_RESPONSE_* / _EVERYTHING3_SEARCH_FLAG_*,
 *     include/该协议3.h 的 EVERYTHING3_PROPERTY_ID_* / EVERYTHING3_PROPERTY_VALUE_TYPE_*
 *   · test/es-ref/ ES (官方命令行客户端, 2026-10-31) —— src/ipc3.h 的同名常量、
 *     src/ipc3.c 的裸管道编解码参考, 以及 src/everything_ipc.h (2026 年更新的窗口消息协议头)
 * 本文件只抄**服务端要用的那部分**, 不抄客户端 API 声明 (那是 该协议3.h 的事, 服务端不调用它们)。
 *
 * 为什么不直接 include 该协议3.h: 它是客户端 API 头 (满篇 dllimport 声明),
 * 而且住在 test/ 里 —— 插件编译不该依赖测试目录。
 *
 * 漂移怎么防: test/evtest15.cpp 链的是**官方** SDK 客户端, 用它自己的常量编解码。
 * 这里任何一个值抄错, 官方客户端当场解不出来 → 用例红。所以这张表由测试锁住,
 * 不是"抄完就没人对账"的第二份事实源。
 *
 * 帧格式 (字节流管道, 不是消息型管道):
 *   请求  [DWORD command][DWORD payloadSize][payload...]
 *   响应  [DWORD status][DWORD payloadSize][payload...]  可连续多帧
 *         status 100 = 还有后续帧, 200 = 末帧, 4xx/5xx = 错误 (错误帧的 payload 要被读掉)
 *   字符串一律 UTF-8, 长度前缀是 VLQ (见下), **不含**结尾 NUL。
 *
 * VLQ (官方叫 len_vlq, 不是 protobuf varint):
 *   v < 0xFF        → 1 字节
 *   否则            → 0xFF, 再写 v-0xFF: < 0xFFFF 用 WORD(2 字节小端)
 *   再否则          → 0xFF 0xFFFF, 再写 v-0xFF-0xFFFF: < 0xFFFFFFFF 用 DWORD
 *   再否则          → 0xFF 0xFFFF 0xFFFFFFFF, 再写 UINT64
 *   每个值只有唯一一种写法。写成 u32 会让 该协议 **静默忽略**查询 (回包结构完整、
 *   total=0, 看着像"没匹配"而不是"格式错"), 这是这条协议最容易栽的地方。
 */
#ifndef EV_IPC3_H
#define EV_IPC3_H

/* ==================== 命令号 (请求) ==================== */
#define EV3_CMD_GET_IPC_PIPE_VERSION              0
#define EV3_CMD_GET_MAJOR_VERSION                 1
#define EV3_CMD_GET_MINOR_VERSION                 2
#define EV3_CMD_GET_REVISION                      3
#define EV3_CMD_GET_BUILD_NUMBER                  4
#define EV3_CMD_GET_TARGET_MACHINE                5
#define EV3_CMD_FIND_PROPERTY_FROM_NAME           6
#define EV3_CMD_SEARCH                            7
#define EV3_CMD_IS_DB_LOADED                      8
#define EV3_CMD_IS_PROPERTY_INDEXED               9
#define EV3_CMD_IS_PROPERTY_FAST_SORT            10
#define EV3_CMD_GET_PROPERTY_NAME                11
#define EV3_CMD_GET_PROPERTY_CANONICAL_NAME      12
#define EV3_CMD_GET_PROPERTY_TYPE                13
#define EV3_CMD_IS_RESULT_CHANGE                 14
#define EV3_CMD_GET_RUN_COUNT                    15
#define EV3_CMD_SET_RUN_COUNT                    16
#define EV3_CMD_INC_RUN_COUNT                    17
#define EV3_CMD_GET_FOLDER_SIZE                  18
#define EV3_CMD_GET_FILE_ATTRIBUTES              19
#define EV3_CMD_GET_FILE_ATTRIBUTES_EX           20
#define EV3_CMD_GET_FIND_FIRST_FILE              21
#define EV3_CMD_GET_RESULTS                      22
#define EV3_CMD_SORT                             23
#define EV3_CMD_WAIT_FOR_RESULT_CHANGE           24
#define EV3_CMD_IS_PROPERTY_RIGHT_ALIGNED        25
#define EV3_CMD_IS_PROPERTY_SORT_DESCENDING      26
#define EV3_CMD_GET_PROPERTY_DEFAULT_WIDTH       27
#define EV3_CMD_GET_JOURNAL_INFO                 28
#define EV3_CMD_READ_JOURNAL                     29

/* ==================== 响应码 ==================== */
#define EV3_RESP_OK_MORE_DATA                   100
#define EV3_RESP_OK                             200
#define EV3_RESP_ERROR_BAD_REQUEST              400
#define EV3_RESP_ERROR_CANCELLED                401
#define EV3_RESP_ERROR_NOT_FOUND                404
#define EV3_RESP_ERROR_OUT_OF_MEMORY            500
#define EV3_RESP_ERROR_INVALID_COMMAND          501

/* ==================== 目标架构 ==================== */
#define EV3_TARGET_MACHINE_UNKNOWN                0
#define EV3_TARGET_MACHINE_X86                    1
#define EV3_TARGET_MACHINE_X64                    2
#define EV3_TARGET_MACHINE_ARM                    3
#define EV3_TARGET_MACHINE_ARM64                  4

/* ==================== search_flags ====================
   低 9 位与窗口消息路线的 EVERYTHING_IPC_MATCH* 逐位同值 (官方两处刻意对齐),
   所以翻译层可以直接吃 IPC3 的 flags, 不需要第二套映射。 */
#define EV3_SEARCH_MATCH_CASE                   0x00000001
#define EV3_SEARCH_MATCH_WHOLEWORD              0x00000002
#define EV3_SEARCH_MATCH_PATH                   0x00000004
#define EV3_SEARCH_REGEX                        0x00000008
#define EV3_SEARCH_MATCH_DIACRITICS             0x00000010
#define EV3_SEARCH_MATCH_PREFIX                 0x00000020
#define EV3_SEARCH_MATCH_SUFFIX                 0x00000040
#define EV3_SEARCH_IGNORE_PUNCTUATION           0x00000080
#define EV3_SEARCH_IGNORE_WHITESPACE            0x00000100
#define EV3_SEARCH_FOLDERS_FIRST_ASCENDING      0x00000000
#define EV3_SEARCH_FOLDERS_FIRST_ALWAYS         0x00000200
#define EV3_SEARCH_FOLDERS_FIRST_NEVER          0x00000400
#define EV3_SEARCH_FOLDERS_FIRST_DESCENDING     0x00000600
#define EV3_SEARCH_FOLDERS_FIRST_MASK           0x00000600
#define EV3_SEARCH_TOTAL_SIZE                   0x00000800
#define EV3_SEARCH_HIDE_RESULT_OMISSIONS        0x00001000
#define EV3_SEARCH_SORT_MIX                     0x00002000
#define EV3_SEARCH_64BIT                        0x00004000
#define EV3_SEARCH_FORCE                        0x00008000

/* 属性请求 flags */
#define EV3_PROP_REQ_FORMAT                     0x00000001
#define EV3_PROP_REQ_HIGHLIGHT                  0x00000002

/* 排序 flags */
#define EV3_SORT_DESCENDING                     0x00000001

/* 结果条目 flags (每个 item 的第一个字节) */
#define EV3_ITEM_FOLDER                         0x01
#define EV3_ITEM_ROOT                           0x02

/* ==================== 属性值类型 ==================== */
#define EV3_VTYPE_NULL                            0
#define EV3_VTYPE_BYTE                            1
#define EV3_VTYPE_WORD                            2
#define EV3_VTYPE_DWORD                           3
#define EV3_VTYPE_DWORD_FIXED_Q1K                 4
#define EV3_VTYPE_UINT64                          5
#define EV3_VTYPE_UINT128                         6
#define EV3_VTYPE_DIMENSIONS                      7
#define EV3_VTYPE_PSTRING                         8
#define EV3_VTYPE_PSTRING_MULTISTRING             9
#define EV3_VTYPE_PSTRING_STRING_REFERENCE       10
#define EV3_VTYPE_SIZE_T                         11
#define EV3_VTYPE_INT32_FIXED_Q1K                12
#define EV3_VTYPE_INT32_FIXED_Q1M                13
#define EV3_VTYPE_PSTRING_FOLDER_REFERENCE       14
#define EV3_VTYPE_PSTRING_FILE_OR_FOLDER_REF     15
#define EV3_VTYPE_BLOB8                          16
#define EV3_VTYPE_DWORD_GET_TEXT                 17
#define EV3_VTYPE_WORD_GET_TEXT                  18
#define EV3_VTYPE_BLOB16                         19
#define EV3_VTYPE_BYTE_GET_TEXT                  20
#define EV3_VTYPE_PROPVARIANT                    21

/* ==================== 属性号 ====================
   只列本插件认得的那些; 完整 418 项见 test/sdk3/include/Everything3.h。
   认不出的属性号 → 请求里带着它就整条回 404 (NOT_FOUND), 不静默丢列:
   丢一列 = 后面所有列在 item 里往前挪, 与 LIST2 漏位是同一种错位事故。 */
#define EV3_PROP_NAME                             0
#define EV3_PROP_PATH                             1
#define EV3_PROP_SIZE                             2
#define EV3_PROP_EXTENSION                        3
#define EV3_PROP_TYPE                             4
#define EV3_PROP_DATE_MODIFIED                    5
#define EV3_PROP_DATE_CREATED                     6
#define EV3_PROP_DATE_ACCESSED                    7
#define EV3_PROP_ATTRIBUTES                       8
#define EV3_PROP_DATE_RECENTLY_CHANGED            9
#define EV3_PROP_RUN_COUNT                       10
#define EV3_PROP_DATE_RUN                        11
#define EV3_PROP_FILE_LIST_NAME                  12
#define EV3_PROP_LENGTH                          18
#define EV3_PROP_NAME_LENGTH                     48
#define EV3_PROP_FULL_PATH_LENGTH                49
#define EV3_PROP_NAME_UTF8_LENGTH               152
#define EV3_PROP_FULL_PATH_UTF8_LENGTH          153
#define EV3_PROP_CHILD_COUNT                    154
#define EV3_PROP_CHILD_FOLDER_COUNT             155
#define EV3_PROP_CHILD_FILE_COUNT               156
#define EV3_PROP_FOLDER_DEPTH                   160
#define EV3_PROP_TOTAL_SIZE                     161
#define EV3_PROP_FULL_PATH                      240
#define EV3_PROP_STEM                           267
#define EV3_PROP_PARENT_NAME                    280
#define EV3_PROP_DESCENDANT_COUNT               282
#define EV3_PROP_DESCENDANT_FOLDER_COUNT        283
#define EV3_PROP_DESCENDANT_FILE_COUNT          284
#define EV3_PROP_PARENT_PATH                    322
#define EV3_PROP_ROOT_NAME                      348
#define EV3_PROP_INVALID_PROPERTY_ID       0xFFFFFFFFu

#endif /* EV_IPC3_H */