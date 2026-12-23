#include "stdafx.h"

#include <stdarg.h>
#include <string.h>

//-----------------------------------------------------------------------------
/// PAC name and address are embedded into a Lua script, so a quote or a
/// backslash in them breaks the script and all alarms of the controller are
/// lost. Truncate and escape the value before embedding.
static void lua_escape_string( char *dst, size_t dst_sz, const char *src )
    {
    if ( dst == NULL || dst_sz == 0 )
        return;

    dst[ 0 ] = 0;
    if ( src == NULL )
        return;

    size_t len = 0;
    for ( const unsigned char *c = (const unsigned char *)src; *c; ++c )
        {
        char esc[ 8 ];
        const char *rep = NULL;

        if ( *c == 0x5C )
            rep = "\\\\";
        else if ( *c == 0x22 )
            rep = "\\\"";
        else if ( *c == 0x0A )
            rep = "\\n";
        else if ( *c == 0x0D )
            rep = "\\r";
        else if ( *c == 0x09 )
            rep = "\\t";
        else if ( *c < 0x20 )
            {
            // Lua 5.1 llex.c readescape() parses \ddd as a decimal
            // number, so format the escape in decimal to stay lossless.
            snprintf( esc, sizeof( esc ), "\\%03u", ( unsigned )*c );
            rep = esc;
            }

        if ( rep == NULL )
            {
            if ( len + 1 >= dst_sz )
                break;
            dst[ len++ ] = (char)*c;
            dst[ len ] = 0;
            }
        else
            {
            if ( len + strlen( rep ) >= dst_sz )
                break;
            strcat( dst, rep );
            len += strlen( rep );
            }
        }
    }
//-----------------------------------------------------------------------------
/// snprintf into a growing buffer with tracking of the free space.
static size_t append_fmt( char *dst, size_t cap, size_t off,
    const char *fmt, ... )
    {
    if ( off + 1 >= cap )
        return off;

    va_list ap;
    va_start( ap, fmt );
    int n = vsnprintf( dst + off, cap - off, fmt, ap );
    va_end( ap );

    if ( n < 0 )
        return off;
    if ( (size_t)n >= cap - off )
        return cap - 1;
    return off + (size_t)n;
    }
//-----------------------------------------------------------------------------
/// Address of PAC for the bug log: get_PAC() may return 0 for a wrong
/// project number.
static const char *bug_log_pac_address( UINT project_description_id )
    {
    if ( g_PAC_descriptions == NULL )
        return "unknown";

    PAC_cmmctr *PAC = g_PAC_descriptions->get_PAC( project_description_id );
    return ( PAC != NULL ) ? PAC->get_address() : "unknown";
    }
//-----------------------------------------------------------------------------
/// Количество записей в сохранённом снимке g_alarms[...].
static unsigned int g_alarms_cnt[ MAX_PROJECTS_CNT ] = { 0 };

///< Публикуемая хосту «генерация» снимка: любое изменение набора аварий
///< увеличивает её на единицу. Кэш pipe-клиента (EasyDrv) устроен по id,
///< поэтому id обязан меняться всегда, когда изменилось содержимое.
static unsigned int g_pub_id[ MAX_PROJECTS_CNT ] = { 0 };

alarm_manager::alarm_manager()
    {
    for ( int i = 0; i < MAX_PROJECTS_CNT; i++ )
        {
        ///< Экземпляр Lua для работы с ошибками.)
        lua_states[ i ] = lua_open();  /* create state */
        if ( lua_states[ i ] == NULL )
            {
            snprintf( bug_log::msg, bug_log::C_MSG_SIZE,
                "Cannot create Lua state: not enough memory!" );

            BUG_LOG.add_error_msg( "System", "" );

#ifdef DEBUG
            DebugBreak();
#endif // DEBUG
            }

        lua_gc( lua_states[ i ], LUA_GCSTOP, 0 );  /* stop collector during initialization */
        luaL_openlibs( lua_states[ i ] );          /* open libraries */
        lua_gc( lua_states[ i ], LUA_GCRESTART, 0 );

        tolua_PAC_dev_open( lua_states[ i ] );
        }

    memset( g_alarms, 0, sizeof( g_alarms ) );

    // Начинаем последовательность не с нуля: после перезапуска драйвера
    // не должны попасть в id, закешированный хостом от прошлого процесса.
    for ( int i = 0; i < MAX_PROJECTS_CNT; i++ )
        g_pub_id[ i ] = ( unsigned int )GetTickCount() + ( unsigned )i;
    }
//-----------------------------------------------------------------------------
alarm_manager::~alarm_manager()
    {
    for ( int i = 0; i < MAX_PROJECTS_CNT; i++ )
        {
        lua_close( lua_states[ i ] );
        lua_states[ i ] = 0;
        }
    }
//-----------------------------------------------------------------------------
int alarm_manager::add_no_PAC_connection_error( const char *PAC_name,
    UINT project_description_id, const char* PAC_IP_address,
    int PAC_protocol_version )
    {
    if ( project_description_id >= MAX_PROJECTS_CNT )
        return 1;

    const size_t C_STR_SZ = 4608;
    char str[ C_STR_SZ ] = { 0 };
    size_t off = 0;

    // Имя и адрес берутся из конфигурации каналов: кавычка или обратный
    // слэш в них портили Lua-скрипт, и авария об отсутствии связи не
    // появлялась вовсе.
    char PAC_name_safe[ 256 ] = "";
    snprintf( PAC_name_safe, sizeof( PAC_name_safe ), "%s",
        ( PAC_name != NULL ) ? PAC_name : "" );

    char PAC_IP_safe[ 128 ] = "";
    snprintf( PAC_IP_safe, sizeof( PAC_IP_safe ), "%s",
        ( PAC_IP_address != NULL ) ? PAC_IP_address : "" );

    char descr[ 2048 ] = "";
    if ( PAC_protocol_version > G_NON_UNICODE_VERSION )
        {
        // convert_windows1251_to_utf8 не ограничивает размер выхода:
        // символ UTF-8 занимает до 3 байт, буфер взят с запасом.
        char PAC_name_utf8[ 768 ] = "";
        convert_windows1251_to_utf8( PAC_name_utf8, PAC_name_safe );

        // Хост для версии 104 читает всё описание как UTF-8 (get_alarms()
        // перекодирует его в Windows-1251), поэтому литерал тоже должен
        // быть в UTF-8: иначе смешанная строка не конвертируется целиком
        // и имя проекта в аварии приходит в неправильной кодировке.
        snprintf( descr, sizeof( descr ),
            u8"Нет связи с контроллером проекта '%s' (%s)!",
            PAC_name_utf8, PAC_IP_safe );
        }
    else
        {
        snprintf( descr, sizeof( descr ),
            "Нет связи с контроллером проекта '%s' (%s)!",
            PAC_name_safe, PAC_IP_safe );
        }

    char descr_esc[ 4096 ] = "";
    lua_escape_string( descr_esc, sizeof( descr_esc ), descr );

    off = append_fmt( str, C_STR_SZ, off,
        "alarms[ %u ] = {}\n", (unsigned)project_description_id );
    // Жёсткий id совпадал с id предыдущего снимка, и кэш pipe-клиента
    // не перечитывал аварии: выдаём новую генерацию.
    off = append_fmt( str, C_STR_SZ, off,
        "alarms[ %u ].id = %u\n", (unsigned)project_description_id,
        ++g_pub_id[ project_description_id ] );
    off = append_fmt( str, C_STR_SZ, off,
        "alarms[ %u ][ 1 ] = {\n", (unsigned)project_description_id );
    off = append_fmt( str, C_STR_SZ, off,
        "description = \"%s\",\n", descr_esc );
    // Группа для 104 тоже передаётся в UTF-8 (см. описание выше).
    off = append_fmt( str, C_STR_SZ, off,
        ( PAC_protocol_version > G_NON_UNICODE_VERSION )
            ? u8"group       = 'Авария',\n"
            : "group       = 'Авария',\n" );
    off = append_fmt( str, C_STR_SZ, off,
        "type        = AT_SPECIAL,\n" );
    off = append_fmt( str, C_STR_SZ, off,
        "priority    = 1,\n" );
    off = append_fmt( str, C_STR_SZ, off,
        "state       = AS_ALARM,\n" );
    off = append_fmt( str, C_STR_SZ, off, "}\n" );

    lua_State* lua_state = lua_states[ project_description_id ];
    int res = luaL_dostring( lua_state, str );

    if( res != 0 )
        {
        snprintf( bug_log::msg, bug_log::C_MSG_SIZE,
            "Cannot create ""NO PAC RESPOND"", error - ""%s""!",
            lua_tostring( lua_state, -1 ) );
        lua_pop( lua_state, 1 );

        BUG_LOG.add_error_msg( "System",
            bug_log_pac_address( project_description_id ) );
#ifdef DEBUG
        //DebugBreak();
#endif // DEBUG

        return 1;
        }

    // Набор аварий изменился: сбрасываем сохранённый снимок — его строки
    // могли ссылаться на освобождённую память Lua.
    delete [] g_alarms[ project_description_id ];
    g_alarms[ project_description_id ] = 0;
    g_alarms_id[ project_description_id ] = 0;
    g_alarms_cnt[ project_description_id ] = 0;
    alarm_descr[ project_description_id ].clear();
    alarm_group[ project_description_id ].clear();

    return 0;
    }

//-----------------------------------------------------------------------------
int alarm_manager::remove_no_PAC_connection_error( UINT project_description_id )
    {
    if ( project_description_id >= MAX_PROJECTS_CNT )
        return 1;

    const size_t C_STR_SZ = 200;
    char str[ C_STR_SZ ] = { 0 };
    size_t off = 0;

    off = append_fmt( str, C_STR_SZ, off,
        "alarms[ %u ] = {}\n", (unsigned)project_description_id );
    off = append_fmt( str, C_STR_SZ, off,
        "alarms[ %u ].id = %u\n", (unsigned)project_description_id,
        ++g_pub_id[ project_description_id ] );

    lua_State* lua_state = lua_states[ project_description_id ];
    int res = luaL_dostring( lua_state, str );

    if( res != 0 )
        {
        snprintf( bug_log::msg, bug_log::C_MSG_SIZE,
            "Cannot remove ""NO PAC RESPOND"" error!" );
        lua_pop( lua_state, 1 );
        BUG_LOG.add_error_msg( "System",
            bug_log_pac_address( project_description_id ) );
#ifdef DEBUG
        DebugBreak();
#endif // DEBUG

        return 1;
        }

    delete [] g_alarms[ project_description_id ];
    g_alarms[ project_description_id ] = 0;
    g_alarms_id[ project_description_id ] = 0;
    g_alarms_cnt[ project_description_id ] = 0;
    alarm_descr[ project_description_id ].clear();
    alarm_group[ project_description_id ].clear();

    return 0;
    }

//-----------------------------------------------------------------------------
int alarm_manager::get_alarms( unsigned char project_description_id,
    all_alarm &project_alarms, int PAC_protocol_version)
    {
    project_alarms.alarms = 0;
    project_alarms.cnt    = 0;
    project_alarms.id     = 0;

    if ( project_description_id >= MAX_PROJECTS_CNT )
        return 1;

    lua_State* lua_state = lua_states[ project_description_id ];

#ifdef DEBUG_LUA_MEM
    static int counter = 0;
    counter++;
    if ( counter > 1000 )
        {
        snprintf( bug_log::msg, bug_log::C_MSG_SIZE, "Lua memory (alarms) = %d",
            lua_gc( lua_state, LUA_GCCOUNT, 0 ) * 1024 +
            lua_gc( lua_state, LUA_GCCOUNTB, 0 ) );
        BUG_LOG.add_msg( "System", "Control thread" );

        counter = 0;
        }
#endif // DEBUG_LUA_MEM

    u_int_2 id = 0;
    bool meta_ok = true;

    lua_getfield( lua_state, LUA_GLOBALSINDEX, "get_alarms_id" );
    lua_pushnumber( lua_state, project_description_id );
    int res = lua_pcall( lua_state, 1, 1, 0 );

    if( res != 0 )
        {
        snprintf( bug_log::msg, bug_log::C_MSG_SIZE,
            "get_alarms(...) error - '%s'!",
            lua_tostring( lua_state, -1 ) );
        lua_pop( lua_state, 1 );

        BUG_LOG.add_error_msg( "System",
            bug_log_pac_address( project_description_id ) );
#ifdef DEBUG
        DebugBreak();
#endif // DEBUG
        meta_ok = false;
        }
    else
        {
        id = ( u_int_2 ) tolua_tonumber( lua_state, -1, 0 );
        lua_remove( lua_state, -1 );
        }

    unsigned int alarms_cnt = 0;

    lua_getfield( lua_state, LUA_GLOBALSINDEX, "get_alarms_cnt" );
    lua_pushnumber( lua_state, project_description_id );
    res = lua_pcall( lua_state, 1, 1, 0 );

    if( res != 0 )
        {
        snprintf( bug_log::msg, bug_log::C_MSG_SIZE,
            "get_alarms(...) error - '%s'!",
            lua_tostring( lua_state, -1 ) );
        lua_pop( lua_state, 1 );

        BUG_LOG.add_error_msg( "System",
            bug_log_pac_address( project_description_id ) );
#ifdef DEBUG
        DebugBreak();
#endif // DEBUG
        meta_ok = false;
        }
    else
        {
        alarms_cnt = ( unsigned int ) tolua_tonumber( lua_state, -1, 0 );
        lua_remove( lua_state, -1 );
        }

    if ( alarms_cnt > MAX_ALARMS_CNT )
        alarms_cnt = MAX_ALARMS_CNT;

    // Не удалось прочитать метаданные снимка: не трогаем старый и отдаём
    // последний целый (или пустой, если целого ещё нет). Преходящая ошибка
    // скрипта не должна превращаться в «аварий нет» или в обрезанный снимок.
    if ( !meta_ok )
        {
        project_alarms.alarms = g_alarms[ project_description_id ];
        project_alarms.cnt    = g_alarms_cnt[ project_description_id ];
        project_alarms.id     = g_pub_id[ project_description_id ];

        return 0;
        }

    //Проверка на равенство уже полученных ошибок.
    if ( g_alarms[ project_description_id ] != 0 )
        {
        if ( g_alarms_id[ project_description_id ] == id )
            {
            project_alarms.alarms = g_alarms[ project_description_id ];
            project_alarms.cnt    = g_alarms_cnt[ project_description_id ];
            project_alarms.id     = g_pub_id[ project_description_id ];

            return 0;
            }
        }

    // Новый снимок собирается отдельно от старого: кэшем и ответом хосту
    // становится только полностью собранный массив get_alarm(). Иначе
    // обрезанный снимок остался бы в кэшах (наш и на стороне хоста) под id
    // целого.
    bool complete = true;
    alarm *new_alarms = 0;
    std::vector<std::string> new_descr, new_group;

    if ( alarms_cnt )
        {
        // Инициализация значением: alarm - POD, обнуляются все поля (в nil-записи попадают именно они).
        new_alarms = new alarm[ alarms_cnt ]();

        new_descr.resize( alarms_cnt );
        new_group.resize( alarms_cnt );

        for ( unsigned int i = 0; i < alarms_cnt; i++ )
            {
            lua_getfield( lua_state, LUA_GLOBALSINDEX, "get_alarm" );
            lua_pushnumber( lua_state, project_description_id );
            lua_pushnumber( lua_state, i + 1 );
            res = lua_pcall( lua_state, 2, 1, 0 );

            if( res != 0 )
                {
                snprintf( bug_log::msg, bug_log::C_MSG_SIZE,
                    "get_alarms(...) error - '%s'!",
                    lua_tostring( lua_state, -1 ) );
                lua_pop( lua_state, 1 );

                BUG_LOG.add_error_msg( "System",
                    bug_log_pac_address( project_description_id ) );
#ifdef DEBUG
                DebugBreak();
#endif // DEBUG
                complete = false;
                break;
                }

            alarm *src_alarm = (alarm*)tolua_tousertype( lua_state, -1, 0 );
            lua_remove( lua_state, -1 );

            // get_alarm() может вернуть nil (дырка в таблице или ошибка
            // скрипта) — пустая запись вместо разыменования NULL.
            alarm &dst_alarm = new_alarms[ i ];
            if ( src_alarm != 0 )
                dst_alarm = *src_alarm;

            // Описание и группа принадлежат Lua-машине (её строки собираются
            // в мусор), а хост читает их после возврата get_alarms(): копируем
            // тексты в собственную память.
            std::string &descr = new_descr[ i ];
            std::string &group = new_group[ i ];

            descr = ( ( src_alarm != 0 && src_alarm->description != 0 )
                ? src_alarm->description : "" );
            group = ( ( src_alarm != 0 && src_alarm->group != 0 )
                ? src_alarm->group : "" );

            if ( PAC_protocol_version > G_NON_UNICODE_VERSION )
                {
                std::vector<char> tmp( descr.size() + 1 );
                if ( convert_utf8_to_windows1251( descr.c_str(), &tmp[ 0 ],
                        tmp.size() ) == 1 )
                    descr.assign( &tmp[ 0 ] );

                tmp.resize( group.size() + 1 );
                if ( convert_utf8_to_windows1251( group.c_str(), &tmp[ 0 ],
                        tmp.size() ) == 1 )
                    group.assign( &tmp[ 0 ] );
                }

            // Транспорт передаёт строки фиксированными приёмниками:
            // load_from_stream() на стороне хоста memcpy-ит их в буферы
            // MAX_DESCR_LEN / MAX_GROUP_LEN без проверки границ.
            if ( descr.size() > MAX_DESCR_LEN - 1 )
                descr.resize( MAX_DESCR_LEN - 1 );
            if ( group.size() > MAX_GROUP_LEN - 1 )
                group.resize( MAX_GROUP_LEN - 1 );

            dst_alarm.description = (char*)descr.c_str();
            dst_alarm.group       = (char*)group.c_str();
            }
        }

    if ( complete )
        {
        delete [] g_alarms[ project_description_id ];
        alarm_descr[ project_description_id ].clear();
        alarm_group[ project_description_id ].clear();

        g_alarms[ project_description_id ] = new_alarms;
        new_alarms = 0;
        alarm_descr[ project_description_id ].swap( new_descr );
        alarm_group[ project_description_id ].swap( new_group );

        g_alarms_id[ project_description_id ]  = id;
        g_alarms_cnt[ project_description_id ] = alarms_cnt;

        // Содержимое изменилось - хост обязан принять снимок с новым id.
        ++g_pub_id[ project_description_id ];
        }
    else
        {
        // Ошибка скрипта на середине: старый целый снимок остаётся кэшем
        // и ответом, черновик выбрасываем.
        delete [] new_alarms;
        }

    project_alarms.alarms = g_alarms[ project_description_id ];
    project_alarms.cnt    = g_alarms_cnt[ project_description_id ];
    project_alarms.id     = g_pub_id[ project_description_id ];

    return 0;
    }

//-----------------------------------------------------------------------------
int alarm_manager::add_PAC_errors( const char *LUA_str,
    unsigned char project_description_id )
    {
    if ( project_description_id >= MAX_PROJECTS_CNT )
        return 1;

    lua_State* lua_state = lua_states[ project_description_id ];

    static unsigned long int gc_counter[ MAX_PROJECTS_CNT ] = { 0 };
    gc_counter[ project_description_id ]++;
    if ( gc_counter[ project_description_id ] > AM_GARBAGE_CYCLE )
        {
        // Полная уборка мусора каждые n итераций.
        lua_gc( lua_state, LUA_GCCOLLECT, 0 );
        gc_counter[ project_description_id ] = 0;
        }

    int res = luaL_dostring( lua_state, LUA_str );

    if( res != 0 )
        {
        PAC_cmmctr *PAC =
            ( g_PAC_descriptions != NULL )
                ? g_PAC_descriptions->get_PAC( project_description_id )
                : NULL;
        const char *PAC_name_log =
            ( PAC != NULL ) ? PAC->get_name() : "unknown";
        const char *PAC_addr_log =
            ( PAC != NULL ) ? PAC->get_address() : "unknown";

        snprintf( bug_log::msg, bug_log::C_MSG_SIZE,
            "Cannot process PAC errors, error - ""%s""!",
            lua_tostring( lua_state, -1 ) );
        lua_pop( lua_state, 1 );

        BUG_LOG.add_error_msg( PAC_name_log, PAC_addr_log );

        BUG_LOG.add_msg_once( PAC_name_log, PAC_addr_log, LUA_str );
#ifdef DEBUG
        DebugBreak();
#endif // DEBUG

        return 1;
        }

    return 0;
    }
//-----------------------------------------------------------------------------
//-----------------------------------------------------------------------------