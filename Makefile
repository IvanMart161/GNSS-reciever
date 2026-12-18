.PHONY: run gen clean

all: run

gen:
	@cmake -B build
	@cmake --build build --target gen -j4

run:
	@cmake -B build
	@cmake --build build --target run -j4

clean:
	@rm -rf build bin/*.bin
