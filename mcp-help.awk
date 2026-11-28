# Embed the shipped manual without a runtime filesystem dependency.
BEGIN { print "static const char mcp_help[] =" }
{
    printf "\""
    for (i = 1; i <= length($0); i++) {
        c = substr($0, i, 1)
        if (c == "\\") printf "\\\\"
        else if (c == "\"") printf "\\\""
        else if (c == "\t") printf "\\t"
        else if (c == "\r") printf "\\r"
        else printf "%s", c
    }
    print "\\n\""
}
END { print ";" }
