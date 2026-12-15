#!/usr/bin/env bash
#
# modules.sh — 금고 커널 모듈 8개를 한 번에 빌드·적재·내리기
#
# 사용법 (repo 어디서 실행해도 됨, sudo는 스크립트가 필요할 때만 부름)
#   ./scripts/modules.sh                 모두 적재 (.ko가 없으면 먼저 빌드)
#   ./scripts/modules.sh load            위와 같음
#   ./scripts/modules.sh load -b         모두 다시 빌드한 뒤 적재
#   ./scripts/modules.sh load button encoder   골라서 적재
#   ./scripts/modules.sh unload          모두 내리기 (적재 반대 순서)
#   ./scripts/modules.sh reload          내리고 다시 적재 (코드 고친 뒤: reload -b)
#   ./scripts/modules.sh status          적재 여부와 /dev 장치 파일 확인
#   ./scripts/modules.sh build           빌드만
#   ./scripts/modules.sh clean           빌드 결과 지우기
#
# 옵션
#   -b, --build     적재 전에 항상 다시 빌드
#   -n, --dry-run   실행할 명령만 출력하고 실제로는 실행하지 않음
#   -h, --help      도움말
#
# 환경 변수
#   KDIR=...   커널 소스 위치. 안 주면 /lib/modules/$(uname -r)/build (파이의 커널 헤더)가
#              있을 때 그걸 쓰고, 없으면 각 Makefile 기본값을 씀
#   SERVO_PARAMS="lock_angle=10 open_angle=100"   모듈 옵션 (모듈 이름 대문자 + _PARAMS)
#   LED_PARAMS="init_mask=0x04"
#   SHIFT595_PARAMS="debug=1"
#
# 예: KDIR=/lib/modules/$(uname -r)/build SERVO_PARAMS="open_angle=100" ./scripts/modules.sh reload -b

set -u

# 적재 순서. 내릴 때는 이 반대 순서.
ALL_MODULES=(shift595 led lcd matrix buzzer servo button encoder)

# 모듈마다 만들어지는 장치 파일
declare -A DEVS=(
    [shift595]="/dev/shift595"
    [led]="/dev/safe_led"
    [lcd]="/dev/lcd0 /dev/lcd1"
    [matrix]="/dev/matrix"
    [buzzer]="/dev/buzzer"
    [servo]="/dev/servo"
    [button]="/dev/button"
    [encoder]="/dev/encoder"
)

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO_DIR="$(dirname "$SCRIPT_DIR")"
MOD_DIR="$REPO_DIR/modules"

# 커널 소스: 직접 준 KDIR > 지금 커널의 헤더 > Makefile 기본값
if [ -z "${KDIR:-}" ] && [ -d "/lib/modules/$(uname -r)/build" ]; then
    KDIR="/lib/modules/$(uname -r)/build"
fi

DRY_RUN=0
FORCE_BUILD=0
FAILED=()

if [ -t 1 ]; then
    GREEN=$'\e[32m'; RED=$'\e[31m'; YELLOW=$'\e[33m'; BOLD=$'\e[1m'; RESET=$'\e[0m'
else
    GREEN=""; RED=""; YELLOW=""; BOLD=""; RESET=""
fi

ok()   { echo "  ${GREEN}OK${RESET}    $*"; }
skip() { echo "  ${YELLOW}SKIP${RESET}  $*"; }
fail() { echo "  ${RED}FAIL${RESET}  $*"; }

usage() { sed -n '3,27p' "${BASH_SOURCE[0]}" | sed 's/^# \{0,1\}//'; }

# 명령 실행 (dry-run이면 출력만)
run() {
    if [ "$DRY_RUN" -eq 1 ]; then
        echo "  + $*"
        return 0
    fi
    "$@"
}

# root가 아니면 sudo를 붙인다. 빌드는 sudo 없이 해야 파일이 root 소유가 되지 않는다.
SUDO=""
if [ "$(id -u)" -ne 0 ]; then
    SUDO="sudo"
fi

is_loaded() {
    grep -q "^$1 " /proc/modules 2>/dev/null
}

ko_path() {
    echo "$MOD_DIR/$1/$1.ko"
}

build_one() {
    local m="$1"
    echo "${BOLD}[build] $m${RESET}"
    if [ ! -f "$MOD_DIR/$m/Makefile" ]; then
        fail "$m: $MOD_DIR/$m/Makefile 없음"
        FAILED+=("$m")
        return 1
    fi
    if [ "$DRY_RUN" -eq 1 ]; then
        run make -C "$MOD_DIR/$m" ${KDIR:+KDIR="$KDIR"}
        return 0
    fi
    if make -C "$MOD_DIR/$m" ${KDIR:+KDIR="$KDIR"} >/tmp/modules_build_$m.log 2>&1; then
        ok "$m.ko"
    else
        fail "$m 빌드 실패 (로그: /tmp/modules_build_$m.log)"
        tail -n 15 "/tmp/modules_build_$m.log" | sed 's/^/        /'
        FAILED+=("$m")
        return 1
    fi
}

# .ko가 지금 커널용으로 빌드됐는지 (다르면 insmod가 Invalid module format)
check_vermagic() {
    local ko="$1" running built
    command -v modinfo >/dev/null 2>&1 || return 0
    running="$(uname -r)"
    built="$(modinfo -F vermagic "$ko" 2>/dev/null | awk '{print $1}')"
    if [ -n "$built" ] && [ "$built" != "$running" ]; then
        echo "        ${YELLOW}주의${RESET}: $(basename "$ko")는 $built 용, 지금 커널은 $running (-b로 다시 빌드하거나 KDIR 확인)"
    fi
}

load_one() {
    local m="$1" ko params_var params dev missing=""
    ko="$(ko_path "$m")"

    if is_loaded "$m"; then
        skip "$m (이미 적재됨, 다시 올리려면 reload)"
        return 0
    fi

    if [ "$FORCE_BUILD" -eq 1 ] || [ ! -f "$ko" ]; then
        build_one "$m" || return 1
    fi
    if [ "$DRY_RUN" -eq 0 ] && [ ! -f "$ko" ]; then
        fail "$m: $ko 없음"
        FAILED+=("$m")
        return 1
    fi

    # 모듈 옵션: SERVO_PARAMS, LED_PARAMS ...
    params_var="$(echo "$m" | tr '[:lower:]' '[:upper:]')_PARAMS"
    params="${!params_var:-}"

    # shellcheck disable=SC2086
    if run $SUDO insmod "$ko" $params; then
        if [ "$DRY_RUN" -eq 0 ]; then
            sleep 0.2    # udev가 /dev 파일을 만들 시간
            for dev in ${DEVS[$m]}; do
                [ -e "$dev" ] || missing="$missing $dev"
            done
        fi
        if [ -n "$missing" ]; then
            fail "$m 적재는 됐지만 장치 파일 없음:$missing"
            FAILED+=("$m")
        else
            ok "$m  →  ${DEVS[$m]}${params:+  ($params)}"
        fi
    else
        fail "$m insmod 실패"
        check_vermagic "$ko"
        if [ "$DRY_RUN" -eq 0 ]; then
            $SUDO dmesg 2>/dev/null | tail -n 5 | sed 's/^/        dmesg: /'
        fi
        FAILED+=("$m")
        return 1
    fi
}

unload_one() {
    local m="$1"
    if ! is_loaded "$m"; then
        skip "$m (적재 안 됨)"
        return 0
    fi
    if run $SUDO rmmod "$m"; then
        ok "$m 내림"
    else
        fail "$m rmmod 실패 (장치를 연 프로그램이 있으면 먼저 끄기: safe_game, 테스트 등)"
        FAILED+=("$m")
        return 1
    fi
}

status_one() {
    local m="$1" dev state devs=""
    if is_loaded "$m"; then
        state="${GREEN}loaded${RESET}  "
    else
        state="${RED}not loaded${RESET}"
    fi
    for dev in ${DEVS[$m]}; do
        if [ -e "$dev" ]; then devs="$devs $dev"; else devs="$devs ${RED}(없음 $dev)${RESET}"; fi
    done
    printf "  %-9s %s %s\n" "$m" "$state" "$devs"
}

reverse() {
    local i out=()
    for ((i = $# ; i > 0 ; i--)); do out+=("${!i}"); done
    echo "${out[@]}"
}

# ── 인자 읽기 ──
CMD="load"
MODULES=()
for arg in "$@"; do
    case "$arg" in
        load|unload|reload|status|build|clean) CMD="$arg" ;;
        -b|--build) FORCE_BUILD=1 ;;
        -n|--dry-run) DRY_RUN=1 ;;
        -h|--help) usage; exit 0 ;;
        -*) echo "알 수 없는 옵션: $arg"; usage; exit 2 ;;
        *)
            if [ -n "${DEVS[$arg]+x}" ]; then
                MODULES+=("$arg")
            else
                echo "알 수 없는 모듈: $arg (가능: ${ALL_MODULES[*]})"
                exit 2
            fi
            ;;
    esac
done

# 고른 게 없으면 전부. 골랐어도 정해진 순서대로 정렬.
SELECTED=()
for m in "${ALL_MODULES[@]}"; do
    if [ ${#MODULES[@]} -eq 0 ] || [[ " ${MODULES[*]} " == *" $m "* ]]; then
        SELECTED+=("$m")
    fi
done

[ "$DRY_RUN" -eq 1 ] && echo "${YELLOW}(dry-run: 명령만 출력)${RESET}"

case "$CMD" in
    build)
        for m in "${SELECTED[@]}"; do build_one "$m"; done
        ;;
    clean)
        for m in "${SELECTED[@]}"; do
            run make -C "$MOD_DIR/$m" ${KDIR:+KDIR="$KDIR"} clean >/dev/null 2>&1 && ok "$m clean"
        done
        ;;
    load)
        echo "${BOLD}[load] ${SELECTED[*]}${RESET}"
        for m in "${SELECTED[@]}"; do load_one "$m"; done
        ;;
    unload)
        echo "${BOLD}[unload]${RESET}"
        for m in $(reverse "${SELECTED[@]}"); do unload_one "$m"; done
        ;;
    reload)
        echo "${BOLD}[unload]${RESET}"
        for m in $(reverse "${SELECTED[@]}"); do unload_one "$m"; done
        echo "${BOLD}[load] ${SELECTED[*]}${RESET}"
        for m in "${SELECTED[@]}"; do load_one "$m"; done
        ;;
    status)
        echo "${BOLD}[status]${RESET}"
        for m in "${SELECTED[@]}"; do status_one "$m"; done
        exit 0
        ;;
esac

echo
if [ ${#FAILED[@]} -eq 0 ]; then
    echo "${GREEN}완료${RESET}"
    exit 0
else
    echo "${RED}실패: ${FAILED[*]}${RESET}  (자세한 내용: dmesg | tail -30)"
    exit 1
fi
