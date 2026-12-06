# bash completion for hyperfinder.
# Source it (or install it into bash-completion's dir) and the option list,
# the option arguments and the file paths complete as expected.

_hyperfinder() {
    local cur prev
    cur="${COMP_WORDS[COMP_CWORD]}"
    prev="${COMP_WORDS[COMP_CWORD-1]}"

    case "$prev" in
        --sort)
            COMPREPLY=($(compgen -W "size mtime" -- "$cur"))
            return
            ;;
        --color)
            COMPREPLY=($(compgen -W "auto always never" -- "$cur"))
            return
            ;;
        --type)
            COMPREPLY=($(compgen -W "f d l fd fl dl fdl" -- "$cur"))
            return
            ;;
        --exec|--exec-batch)
            # The command template: complete program names.
            COMPREPLY=($(compgen -c -- "$cur"))
            return
            ;;
        -j|--threads|--max-depth|--max-results)
            # A plain number; offer nothing.
            return
            ;;
        --exclude|--ext|--min-size|--max-size|--newer-than|--older-than|--content|--content-max-size)
            # Values may name files or are free-form; fall back to paths.
            COMPREPLY=($(compgen -f -- "$cur"))
            return
            ;;
    esac

    case "$cur" in
        -*)
            COMPREPLY=($(compgen -W "--help --version --threads --ignore-case
                --case-sensitive --glob --regex --max-depth --max-results
                --absolute --type --quiet --exec --exec-batch --sort --exclude --ext
                --hidden --gitignore --min-size --max-size --newer-than --older-than --content
                --content-max-size --follow-symlinks --count --json --print0
                --no-color --color" -- "$cur"))
            ;;
        *)
            COMPREPLY=($(compgen -f -- "$cur"))
            ;;
    esac
}
complete -o filenames -F _hyperfinder hyperfinder
