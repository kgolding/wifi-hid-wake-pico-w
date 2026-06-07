buildit:
	rm -rf build && \
	mkdir build && \
	cd build && \
	PICO_SDK_PATH=../pico-sdk cmake .. && \
	make -j
