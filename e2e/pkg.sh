# bober pkg: its help, a key, and the packages of a build. What it asks the registry is tested in src/registry.test.bob.
"$bober" pkg --help > all
cat all
"$bober" help pkg | cmp - all
"$bober" pkg publish --help > publish
cat publish
"$bober" help pkg publish | cmp - publish
bad() { echo "+ bober $*"; "$bober" "$@" || echo "exit $?"; }
bad pkg
bad pkg bogus
bad pkg add -dve @acme.com/api
bad pkg add
bad pkg add @acme.com/api
bad pkg ls
bad pkg keygen now
export HOME="$PWD"
unset BOBER_KEY
bad pkg publish 1.2.0 https://acme.com/api.tgz 2>&1 | sed "s|$PWD|~|"
"$bober" pkg keygen 2> told | cut -d ' ' -f 1
sed "s|$PWD|~|" told
"$bober" pkg keygen 2>&1 | sed "s|$PWD|~|"
bad pkg publish 1.2 https://acme.com/api.tgz
mkdir -p app/sub lib api
echo '{"name": "@local/app", "deps": {"@acme.com/api": "../api"}}' > app/bober.pkg
echo '{"name": "@acme.com/api", "deps": {"@local/lib": "../lib"}}' > api/bober.pkg
echo '{"name": "@local/lib"}' > lib/bober.pkg
mkdir "_My App-" ./---
(cd "_My App-" && "$bober" init < /dev/null && cat bober.pkg)
(cd ./--- && "$bober" init < /dev/null && cat bober.pkg)
(cd lib/.. && bad init @acme.com/Api)
mkdir unnamed
echo '{}' > unnamed/bober.pkg
(cd unnamed && bad pkg ls)
(unset HOME; BOBER_CACHE="$PWD" bad pkg publish 1.2.0 https://acme.com/api.tgz)
echo "BOBER_KEY needs no file, comes before one, and is as if not set when empty"
key=$(cat .config/bober/key)
(unset HOME; BOBER_KEY="$key" BOBER_CACHE="$PWD" bad pkg publish 1.2.0 http://acme.com/api.tgz)
BOBER_KEY="$key" bad pkg publish -key none 1.2.0 http://acme.com/api.tgz
BOBER_KEY=secret bad pkg publish 1.2.0 http://acme.com/api.tgz
BOBER_KEY= bad pkg publish 1.2.0 http://acme.com/api.tgz
bad pkg publish 1.2.0 http://acme.com/api.tgz
cd app/sub
"$bober" pkg ls
bad pkg add @local/lib
