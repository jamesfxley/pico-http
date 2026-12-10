# lwIP for a host build of pico_http::lwip_raw: its core and IPv4 sources from
# an lwIP source tree, the unix port's arch/ headers and this directory's
# lwipopts.h. The port's sys_arch.c is not built: with NO_SYS it adds only a
# wall clock and a random source, which the program supplies so that time is
# deterministic.
#
# The host tests, and the consumer gate's producer and consumer, each build
# their lwIP from here, so that the package and the program linking it are
# compiled against one configuration (technical specification §3.2).

# The directory of lwipopts.h. A function reads it when it runs, after the
# including file has finished, so it is captured here.
set(pico_http_host_lwipopts_dir "${CMAKE_CURRENT_LIST_DIR}/lwipopts")

# Creates the static library <target> from the lwIP tree <lwip_dir>. The
# preprocessor definitions after DEFINITIONS select options in lwipopts.h; they
# are PUBLIC, so every source that includes lwIP's headers through <target>
# sees the configuration lwIP was compiled with.
function(pico_http_add_host_lwip target lwip_dir)
    cmake_parse_arguments(PARSE_ARGV 2 arg "" "" "DEFINITIONS")
    if(arg_UNPARSED_ARGUMENTS)
        message(FATAL_ERROR
            "pico_http_add_host_lwip: unexpected arguments "
            "${arg_UNPARSED_ARGUMENTS}")
    endif()

    # lwIP's own file lists (src/Filelists.cmake) also configure its
    # documentation into the source tree, so the lists are repeated here: the
    # core and IPv4 sources. The configuration selects what each file
    # compiles.
    set(core
        init def dns inet_chksum ip mem memp netif pbuf raw stats sys altcp
        altcp_alloc altcp_tcp tcp tcp_in tcp_out timeouts udp)
    set(core4
        acd autoip dhcp etharp icmp igmp ip4_frag ip4 ip4_addr)
    set(sources "")
    foreach(name IN LISTS core)
        list(APPEND sources "${lwip_dir}/src/core/${name}.c")
    endforeach()
    foreach(name IN LISTS core4)
        list(APPEND sources "${lwip_dir}/src/core/ipv4/${name}.c")
    endforeach()

    add_library(${target} STATIC ${sources})

    # lwIP is third-party C: it takes no pico_http_strict flags. Its headers
    # are SYSTEM so that the strict flags of the sources including them do not
    # apply.
    target_include_directories(${target} SYSTEM PUBLIC
        "${lwip_dir}/src/include"
        "${lwip_dir}/contrib/ports/unix/port/include"
        "${pico_http_host_lwipopts_dir}"
    )

    if(arg_DEFINITIONS)
        target_compile_definitions(${target} PUBLIC ${arg_DEFINITIONS})
    endif()

    # The profile definitions select the window and pool sizes.
    target_link_libraries(${target} PUBLIC pico_http::config)
endfunction()
