# Group repeated warnings within a file, keeping each location and every error.
cat > schedules.bob <<'X'
class ApiError {}
class OtherError {}
function first() { throw new ApiError() }
function other() { throw new OtherError() }
function second() {
	throw new ApiError()
}
function third() { throw new ApiError() }
X
cat > tasks.bob <<'X'
class ApiError {}
function task() { throw new ApiError() }
X
"$bober" check schedules.bob tasks.bob

cat > errors.bob <<'X'
const a: i32 = "bad"
const b: i32 = "bad"
X
"$bober" check errors.bob
