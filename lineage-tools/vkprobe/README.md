# vkprobe

One-shot check of whether Monado's Vulkan compositor can run on LineageOS on the Quest 1.
Logs loader properties and driver files, instance and device extensions against Monado's
Android lists, vkCreateDevice (bare and with Monado's required set), a GPU clear with fence,
an AHardwareBuffer imported as a VkImage, and sync_fd support. Ends with a RESULT line.

Built in the cloud with clang 18 + lld, no NDK (`./build.sh`; needs Vulkan-Headers v1.1.128 in
hdr/vh). Not run yet: the cloud container cannot run Android binaries.
sha256 of the built binary: c92795e66b6e32d55b14334fe86e59ff1b93a3bf54e7007de1c94e9d63d3ebe3
